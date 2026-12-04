// SPDX-License-Identifier: GPL-3.0-or-later
#include "sdr_console.h"

#include <stdexcept>

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <mutex>
#include <type_traits>

namespace {
void initializeRepeaterSockets() {
    struct Winsock {
        Winsock() {
            WSADATA data{};
            const int error = WSAStartup(MAKEWORD(2, 2), &data);
            if (error) throw std::runtime_error("Could not initialize Windows networking for SDR Console (" +
                                                std::to_string(error) + ").");
        }
        ~Winsock() { WSACleanup(); }
    };
    static const Winsock winsock;
}

template<class Function>
Function loadFunction(HMODULE dll, const char* name) {
    const auto address = dll ? GetProcAddress(dll, name) : nullptr;
    Function function = nullptr;
    static_assert(sizeof(function) == sizeof(address));
    std::memcpy(&function, &address, sizeof(function));
    return function;
}

bool isFile(const std::filesystem::path& path) {
    const auto attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

std::filesystem::path runningConsoleRepeater() {
    constexpr auto executableName = L"SDR Console.exe";
    const auto handle = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (handle == INVALID_HANDLE_VALUE) return {};
    const std::unique_ptr<void, decltype(&CloseHandle)> snapshot(handle, CloseHandle);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (auto more = Process32FirstW(snapshot.get(), &entry); more;
         more = Process32NextW(snapshot.get(), &entry)) {
        if (CompareStringOrdinal(entry.szExeFile, -1, executableName, -1, TRUE) != CSTR_EQUAL) continue;

        const std::unique_ptr<void, decltype(&CloseHandle)> process(
            OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID), CloseHandle);
        if (!process) continue;
        std::wstring image(32768, L'\0');
        DWORD length = static_cast<DWORD>(image.size());
        if (!QueryFullProcessImageNameW(process.get(), 0, image.data(), &length)) continue;
        image.resize(length);
        const std::filesystem::path executable(image);
        if (!executable.is_absolute() ||
            CompareStringOrdinal(executable.filename().c_str(), -1, executableName, -1, TRUE) != CSTR_EQUAL)
            continue;

        const auto path = executable.parent_path() / L"SDRRepeater.dll";
        if (isFile(path)) return path;
    }
    return {};
}

std::wstring setupValue(HKEY key, const wchar_t* name) {
    constexpr DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ;
    DWORD bytes = 0;
    if (RegGetValueW(key, nullptr, name, flags, nullptr, nullptr, &bytes) != ERROR_SUCCESS || !bytes)
        return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(key, nullptr, name, flags, nullptr, value.data(), &bytes) != ERROR_SUCCESS)
        return {};
    value.resize(std::char_traits<wchar_t>::length(value.c_str()));
    return value;
}

std::filesystem::path registeredDirectory(DWORD view) {
    constexpr auto key = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\SDR-Radio.com (V3)";
    HKEY handle = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_QUERY_VALUE | view, &handle) != ERROR_SUCCESS) return {};
    const std::unique_ptr<std::remove_pointer_t<HKEY>, decltype(&RegCloseKey)> registry(handle, RegCloseKey);
    const std::filesystem::path location(setupValue(registry.get(), L"InstallLocation"));
    if (location.is_absolute() && isFile(location / L"SDRRepeater.dll")) return location;

    // The SDR Console installer may record only the uninstaller command.
    const auto command = setupValue(registry.get(), L"UninstallString");
    if (command.empty()) return {};
    int argc = 0;
    auto* argv = CommandLineToArgvW(command.c_str(), &argc);
    const std::unique_ptr<wchar_t*, decltype(&LocalFree)> args(argv, LocalFree);
    if (!argv || argc == 0) return {};
    const std::filesystem::path uninstaller(argv[0]);
    return uninstaller.is_absolute() ? uninstaller.parent_path() : std::filesystem::path{};
}

std::filesystem::path findRepeater(const SdrConsoleSettings& settings) {
    if (!settings.dllPath.empty()) {
        const std::filesystem::path path(settings.dllPath);
        if (path.is_absolute() &&
            CompareStringOrdinal(path.filename().c_str(), -1, L"SDRRepeater.dll", -1, TRUE) == CSTR_EQUAL &&
            isFile(path)) return path;
        return {};
    }
    const auto running = runningConsoleRepeater();
    if (!running.empty()) return running;

    for (const auto view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
        const auto directory = registeredDirectory(view);
        if (!directory.empty() && isFile(directory / L"SDRRepeater.dll")) return directory / L"SDRRepeater.dll";
    }
    wchar_t programFiles[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PROGRAM_FILES, nullptr, SHGFP_TYPE_CURRENT, programFiles))) {
        const auto path = std::filesystem::path(programFiles) / L"SDR-Radio.com (V3)" / L"SDRRepeater.dll";
        if (isFile(path)) return path;
    }
    return {};
}

struct Repeater {
    using IqCallback = void (CALLBACK*)(const void*, int, int);
    using RadioCallback = void (CALLBACK*)(const wchar_t*, long long, unsigned);
    using Open = int (*)(const wchar_t*, const wchar_t*, unsigned short, unsigned short, HWND, IqCallback, RadioCallback);
    using Close = void (*)();
    Open open = nullptr;
    Close close = nullptr;
};

const Repeater& repeater() {
    // Retain a loaded bridge while the process is running and retry a missing one.
    static Repeater api;
    if (!api.open || !api.close) {
        std::wstring exe(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        if (!length || length == exe.size()) return api;
        exe.resize(length);
        const auto bridge = std::filesystem::path(exe).parent_path() / L"MorseSkimmerSdrConsole.dll";
        auto module = LoadLibraryExW(bridge.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module && GetLastError() == ERROR_INVALID_PARAMETER)
            module = LoadLibraryExW(bridge.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (module) {
            const auto open = loadFunction<Repeater::Open>(module, "openSdrConsoleRepeater");
            const auto close = loadFunction<Repeater::Close>(module, "closeSdrConsoleRepeater");
            if (open && close) api = {open, close};
            else FreeLibrary(module);
        }
    }
    return api;
}

class SdrConsoleCapture final : public DesktopAudioCapture {
public:
    SdrConsoleCapture(const std::filesystem::path& vendorPath, const SdrConsoleSettings& settings) {
        initializeRepeaterSockets();
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (active_) throw std::runtime_error("An SDR Console Data Repeater stream is already open.");
            active_ = this;
        }
        const int result = repeater().open(vendorPath.c_str(), settings.host.c_str(), settings.port,
                                          settings.listener, GetActiveWindow(), receiveIq, receiveRadio);
        if (result <= 0) {
            const std::lock_guard<std::mutex> lock(mutex_);
            active_ = nullptr;
            if (result == -ERROR_PROC_NOT_FOUND)
                throw std::runtime_error("SDRRepeater.dll does not expose the required Data Repeater interface. Update SDR Console V3.");
            if (result < 0)
                throw std::runtime_error("Could not load SDRRepeater.dll (Windows error " + std::to_string(-result) + ").");
            throw std::runtime_error("Could not connect to the SDR Console Data Repeater.");
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        lastPacket_ = GetTickCount64();
    }

    ~SdrConsoleCapture() override {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            active_ = nullptr;
        }
        repeater().close();
    }

    CaptureSpectrum spectrumInfo() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!sourceRate_ || center_ <= 0) return {};
        if (sourceRate_ < 8000 || sourceRate_ > std::numeric_limits<int>::max())
            throw std::runtime_error("The SDR Console I/Q sample rate is invalid.");
        acknowledgedCenter_ = center_;
        acknowledgedRate_ = sourceRate_;
        return {center_, static_cast<int>(sourceRate_)};
    }

    std::size_t read(std::int16_t* output, std::size_t frames) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (GetTickCount64() - lastPacket_ >= 5000)
            throw std::runtime_error("No I/Q data from SDR Console. Start the radio and check the UDP listener port.");
        if (center_ <= 0 || center_ != acknowledgedCenter_ || sourceRate_ != acknowledgedRate_) return 0;
        position_ = std::max(position_, oldest_);
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(frames, written_ - position_));
        for (std::size_t i = 0; i < count; ++i) {
            const auto& sample = samples_[position_++ & (capacity - 1)];
            output[2 * i] = sample[0];
            output[2 * i + 1] = sample[1];
        }
        return count;
    }

private:
    using Sample = std::array<std::int16_t, 2>;
    static constexpr std::size_t capacity = 1 << 19;

    static std::int16_t pcm(float value) {
        return static_cast<std::int16_t>(std::clamp(value, -32768.0f, 32767.0f));
    }

    static void CALLBACK receiveRadio(const wchar_t*, long long frequency, unsigned bandwidth) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!active_ || (active_->center_ == frequency && active_->sourceRate_ == bandwidth)) return;
        active_->center_ = frequency;
        active_->sourceRate_ = bandwidth;
        active_->oldest_ = active_->written_;
        active_->position_ = active_->written_;
    }

    static void CALLBACK receiveIq(const void* data, int bits, int frames) {
        if (!data || (bits != 16 && bits != 32) || frames <= 0) return;
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!active_) return;
        auto& capture = *active_;
        if (!capture.sourceRate_ || capture.center_ <= 0) return;
        capture.lastPacket_ = GetTickCount64();
        const auto* pcm16 = static_cast<const std::int16_t*>(data);
        const auto* pcm32 = static_cast<const float*>(data);
        for (int frame = 0; frame < frames; ++frame) {
            auto& sample = capture.samples_[capture.written_++ & (capacity - 1)];
            for (std::size_t channel = 0; channel < sample.size(); ++channel) {
                const auto index = 2 * static_cast<std::size_t>(frame) + channel;
                sample[channel] = bits == 16 ? pcm16[index] : std::isfinite(pcm32[index]) ? pcm(pcm32[index]) : 0;
            }
        }
        if (capture.written_ - capture.oldest_ > capacity) capture.oldest_ = capture.written_ - capacity;
    }

    static inline std::mutex mutex_;
    static inline SdrConsoleCapture* active_ = nullptr;
    unsigned sourceRate_ = 0, acknowledgedRate_ = 0;
    std::int64_t center_ = 0, acknowledgedCenter_ = 0;
    std::uint64_t written_ = 0, oldest_ = 0, position_ = 0, lastPacket_ = GetTickCount64();
    std::vector<Sample> samples_ = std::vector<Sample>(capacity);
};
}

#endif

std::wstring detectSdrConsoleRepeater() {
#ifdef _WIN32
    return findRepeater({}).wstring();
#else
    return {};
#endif
}

std::unique_ptr<DesktopAudioCapture> openSdrConsole(const SdrConsoleSettings& settings) {
#ifdef _WIN32
    const auto path = findRepeater(settings);
    if (path.empty())
        throw std::runtime_error("Could not find SDRRepeater.dll. Start SDR Console and use Auto-detect on the Radio tab, or select the DLL manually.");
    const auto& api = repeater();
    if (!api.open || !api.close)
        throw std::runtime_error("Could not load the Morse Skimmer SDR Console bridge. Check that MorseSkimmerSdrConsole.dll is beside MorseSkimmer.exe.");
    return std::make_unique<SdrConsoleCapture>(path, settings);
#else
    (void)settings;
    throw std::runtime_error("SDR Console V3 requires the installed SDRRepeater.dll and the Morse Skimmer MFC bridge.");
#endif
}
