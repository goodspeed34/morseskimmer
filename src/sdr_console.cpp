// SPDX-License-Identifier: GPL-3.0-or-later
#include "sdr_console.h"

#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <mutex>

namespace {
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

struct Repeater {
    using IqCallback = void (CALLBACK*)(const void*, int, int);
    using RadioCallback = void (CALLBACK*)(const wchar_t*, long long, unsigned);
    using Open = int (*)(const wchar_t*, const wchar_t*, unsigned short, unsigned short, HWND, IqCallback, RadioCallback);
    using Close = void (*)();
    std::filesystem::path vendorPath;
    Open open = nullptr;
    Close close = nullptr;
};

const Repeater& repeater() {
    // Keep the bridge loaded for the process lifetime. The vendor DLL owns worker threads.
    static const Repeater api = [] {
        wchar_t programFiles[MAX_PATH]{};
        if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PROGRAM_FILES, nullptr, SHGFP_TYPE_CURRENT, programFiles)))
            return Repeater{};
        const auto vendor = std::filesystem::path(programFiles) / L"SDR-Radio.com (V3)" / L"SDRRepeater.dll";
        if (!isFile(vendor)) return Repeater{};
        std::wstring exe(32768, L'\0');
        const auto length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
        if (!length || length == exe.size()) return Repeater{};
        exe.resize(length);
        const auto bridge = std::filesystem::path(exe).parent_path() / L"MorseSkimmerSdrConsole.dll";
        const auto module = LoadLibraryExW(bridge.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        return Repeater{vendor, loadFunction<Repeater::Open>(module, "openSdrConsoleRepeater"),
                        loadFunction<Repeater::Close>(module, "closeSdrConsoleRepeater")};
    }();
    return api;
}

class SdrConsoleCapture final : public DesktopAudioCapture {
public:
    SdrConsoleCapture(const SdrConsoleSettings& settings, int rate) : rate_(rate) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (active_) throw std::runtime_error("An SDR Console Data Repeater stream is already open.");
            active_ = this;
        }
        if (!repeater().open(repeater().vendorPath.c_str(), settings.host.c_str(), settings.port,
                             settings.listener, GetActiveWindow(), receiveIq, receiveRadio)) {
            const std::lock_guard<std::mutex> lock(mutex_);
            active_ = nullptr;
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

    std::int64_t centerFrequency() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        acknowledgedCenter_ = center_;
        return center_;
    }

    std::size_t read(std::int16_t* output, std::size_t frames) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (GetTickCount64() - lastPacket_ >= 5000)
            throw std::runtime_error("No I/Q data from SDR Console. Start the radio and check the UDP listener port.");
        if (center_ <= 0 || center_ != acknowledgedCenter_ || !sourceRate_) return 0;
        if (sourceRate_ != filterRate_) configureFilter();
        if (position_ < oldest_ + half_) {
            position_ = oldest_ + half_;
            phase_ = 0;
        }
        std::size_t count = 0;
        for (; count < frames && position_ + half_ < written_; ++count) {
            const auto* filter = weights_.data() + (phase_ * phases / rate_) * taps_;
            float i = 0, q = 0;
            for (std::size_t tap = 0; tap < taps_; ++tap) {
                const auto& sample = samples_[(position_ - half_ + tap) & (capacity - 1)];
                i += filter[tap] * sample[0];
                q += filter[tap] * sample[1];
            }
            output[2 * count] = pcm(i);
            output[2 * count + 1] = pcm(q);
            const auto advance = static_cast<std::uint64_t>(phase_) + sourceRate_;
            position_ += advance / rate_;
            phase_ = static_cast<unsigned>(advance % rate_);
        }
        return count;
    }

private:
    using Sample = std::array<float, 2>;
    static constexpr std::size_t capacity = 1 << 19;
    static constexpr unsigned phases = 64;

    static std::int16_t pcm(float value) {
        return static_cast<std::int16_t>(std::clamp(value, -32768.0f, 32767.0f));
    }

    void configureFilter() {
        if (sourceRate_ < 32000)
            throw std::runtime_error("The SDR Console stream needs at least 32 kHz of I/Q bandwidth.");
        const double ratio = std::min<double>(1, static_cast<double>(rate_) / sourceRate_);
        half_ = static_cast<std::size_t>(std::ceil(12 / ratio));
        if (half_ > 8192)
            throw std::runtime_error("Select a narrower SDR Console stream bandwidth or a higher sample rate.");
        taps_ = half_ * 2 + 1;
        weights_.resize(taps_ * phases);
        constexpr double pi = 3.14159265358979323846;
        const auto cutoff = 0.42 * ratio;
        for (unsigned phase = 0; phase < phases; ++phase) {
            auto* filter = weights_.data() + phase * taps_;
            float sum = 0;
            for (std::size_t tap = 0; tap < taps_; ++tap) {
                const double offset = static_cast<double>(tap) - half_ - static_cast<double>(phase) / phases;
                const double angle = 2 * pi * cutoff * offset;
                const double sinc = angle == 0 ? 1 : std::sin(angle) / angle;
                const double window = 0.5 * (1 + std::cos(pi * (static_cast<double>(tap) - half_) / half_));
                filter[tap] = static_cast<float>(sinc * window);
                sum += filter[tap];
            }
            for (std::size_t tap = 0; tap < taps_; ++tap) filter[tap] /= sum;
        }
        filterRate_ = sourceRate_;
    }

    static void CALLBACK receiveRadio(const wchar_t*, long long frequency, unsigned bandwidth) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!active_ || (active_->center_ == frequency && active_->sourceRate_ == bandwidth)) return;
        active_->center_ = frequency;
        active_->sourceRate_ = bandwidth;
        active_->oldest_ = active_->written_;
        active_->position_ = active_->written_;
        active_->phase_ = 0;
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
                const float value = bits == 16 ? pcm16[index] : pcm32[index];
                sample[channel] = std::isfinite(value) ? value : 0;
            }
        }
        if (capture.written_ - capture.oldest_ > capacity) capture.oldest_ = capture.written_ - capacity;
    }

    static inline std::mutex mutex_;
    static inline SdrConsoleCapture* active_ = nullptr;
    const int rate_;
    unsigned sourceRate_ = 0, filterRate_ = 0, phase_ = 0;
    std::int64_t center_ = 0, acknowledgedCenter_ = 0;
    std::uint64_t written_ = 0, oldest_ = 0, position_ = 0, lastPacket_ = GetTickCount64();
    std::size_t half_ = 0, taps_ = 0;
    std::vector<Sample> samples_ = std::vector<Sample>(capacity);
    std::vector<float> weights_;
};
}

bool sdrConsoleAvailable() {
    const auto& api = repeater();
    return api.open && api.close && isFile(api.vendorPath);
}
#else
bool sdrConsoleAvailable() { return false; }
#endif

std::unique_ptr<DesktopAudioCapture> openSdrConsole(const SdrConsoleSettings& settings, int sampleRate) {
#ifdef _WIN32
    if (sdrConsoleAvailable()) return std::make_unique<SdrConsoleCapture>(settings, sampleRate);
#else
    (void)settings;
    (void)sampleRate;
#endif
    throw std::runtime_error("SDR Console V3 requires the installed SDRRepeater.dll and the Morse Skimmer MFC bridge.");
}
