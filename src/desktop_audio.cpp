// SPDX-License-Identifier: GPL-3.0-or-later
#include "desktop_audio.h"

#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <exception>
#include <mutex>
#include <sstream>

#if __has_include(<audioclientactivationparams.h>)
#include <audioclientactivationparams.h>
#endif
#ifndef VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK
// Older SDKs and Windows targets may omit the process loopback declarations.
enum AUDIOCLIENT_ACTIVATION_TYPE { AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK = 1 };
enum PROCESS_LOOPBACK_MODE { PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE = 0 };
struct AUDIOCLIENT_ACTIVATION_PARAMS {
    AUDIOCLIENT_ACTIVATION_TYPE ActivationType;
    struct {
        DWORD TargetProcessId;
        PROCESS_LOOPBACK_MODE ProcessLoopbackMode;
    } ProcessLoopbackParams;
};
constexpr wchar_t VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK[] = L"VAD\\Process_Loopback";
#endif

namespace {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

struct CloseHandleOnExit {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;

template <typename Function>
Function audioFunction(HMODULE module, const char* name) {
    const auto address = module ? GetProcAddress(module, name) : nullptr;
    Function function{};
    static_assert(sizeof(function) == sizeof(address));
    std::memcpy(&function, &address, sizeof(function));
    return function;
}

auto processActivation() {
    // Resolve at runtime so the normal audio inputs still work on older Windows.
    static const auto activate = []() -> decltype(&ActivateAudioInterfaceAsync) {
        const auto version = audioFunction<LONG (WINAPI*)(OSVERSIONINFOW*)>(
            GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
        OSVERSIONINFOW info{};
        info.dwOSVersionInfoSize = sizeof(info);
        if (!version || version(&info) != 0 || info.dwBuildNumber < 20348) return nullptr;
        static const auto module = LoadLibraryExW(L"mmdevapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return audioFunction<decltype(&ActivateAudioInterfaceAsync)>(module, "ActivateAudioInterfaceAsync");
    }();
    return activate;
}

struct ApplicationWindow {
    DWORD pid;
    std::wstring path;
};

std::vector<ApplicationWindow> applicationWindows() {
    struct Enumeration {
        std::vector<ApplicationWindow> apps;
        std::exception_ptr error;
    } result;
    EnumWindows([](HWND window, LPARAM data) -> BOOL {
        auto& result = *reinterpret_cast<Enumeration*>(data);
        if (!IsWindowVisible(window) || !GetWindowTextLengthW(window)) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (!pid || pid == GetCurrentProcessId() ||
            std::any_of(result.apps.begin(), result.apps.end(), [pid](const auto& app) { return app.pid == pid; }))
            return TRUE;
        const Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
        if (!process) return TRUE;
        try {
            std::wstring path(32768, L'\0');
            DWORD size = static_cast<DWORD>(path.size());
            if (QueryFullProcessImageNameW(process.get(), 0, path.data(), &size)) {
                path.resize(size);
                result.apps.push_back({pid, std::move(path)});
            }
        } catch (...) {
            result.error = std::current_exception();
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&result));
    if (result.error) std::rethrow_exception(result.error);
    return result.apps;
}

bool samePath(const std::wstring& first, const std::wstring& second) {
    return CompareStringOrdinal(first.c_str(), -1, second.c_str(), -1, TRUE) == CSTR_EQUAL;
}

void requireAudio(HRESULT result, const char* message) {
    if (SUCCEEDED(result)) return;
    std::ostringstream error;
    error << message << " (WASAPI 0x" << std::hex << static_cast<std::uint32_t>(result) << ").";
    throw std::runtime_error(error.str());
}

class Apartment {
public:
    Apartment() {
        requireAudio(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "Could not initialize Windows audio");
    }
    ~Apartment() { CoUninitialize(); }
    Apartment(const Apartment&) = delete;
    Apartment& operator=(const Apartment&) = delete;
};

class ProcessActivation final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    explicit ProcessActivation(DWORD pid) {
        if (!ready_) throw std::runtime_error("Could not create the application audio activation event.");
        params_.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        params_.ProcessLoopbackParams = {pid, PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE};
        blob_.vt = VT_BLOB;
        blob_.blob.cbSize = sizeof(params_);
        blob_.blob.pBlobData = reinterpret_cast<BYTE*>(&params_);
    }

    ComPtr<IAudioClient> open() {
        const auto activate = processActivation();
        if (!activate) throw std::runtime_error("Application audio capture requires Windows build 20348 or later.");
        ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
        constexpr auto error = "Could not activate application audio capture";
        requireAudio(activate(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &blob_, this,
                              operation.GetAddressOf()), error);
        if (WaitForSingleObject(ready_.get(), 2000) != WAIT_OBJECT_0)
            throw std::runtime_error("Timed out activating application audio capture.");
        const std::lock_guard<std::mutex> lock(mutex_);
        requireAudio(result_, error);
        if (!audio_) requireAudio(E_UNEXPECTED, error);
        ComPtr<IAudioClient> client;
        requireAudio(audio_.As(&client), error);
        return client;
    }

    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) override {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            const auto result = operation->GetActivateResult(&result_, audio_.GetAddressOf());
            if (FAILED(result)) result_ = result;
        }
        SetEvent(ready_.get());
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (id == __uuidof(IUnknown) || id == __uuidof(IActivateAudioInterfaceCompletionHandler))
            *object = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
        else if (id == __uuidof(IAgileObject))
            *object = static_cast<IAgileObject*>(this);
        if (!*object) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto remaining = --references_;
        if (!remaining) delete this;
        return remaining;
    }

private:
    std::atomic<ULONG> references_{1};
    Handle ready_{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    AUDIOCLIENT_ACTIVATION_PARAMS params_{};
    PROPVARIANT blob_{};
    std::mutex mutex_;
    HRESULT result_ = E_UNEXPECTED;
    ComPtr<IUnknown> audio_;
};

ComPtr<IMMDeviceEnumerator> audioDevices() {
    ComPtr<IMMDeviceEnumerator> devices;
    requireAudio(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(devices.GetAddressOf())), "Could not open the Windows audio device list");
    return devices;
}

std::wstring deviceName(IMMDevice& device) {
    ComPtr<IPropertyStore> store;
    if (FAILED(device.OpenPropertyStore(STGM_READ, store.GetAddressOf()))) return L"Playback device";
    PROPVARIANT name{};
    const auto result = store->GetValue(PKEY_Device_FriendlyName, &name);
    const std::wstring label = SUCCEEDED(result) && name.vt == VT_LPWSTR && name.pwszVal ?
        name.pwszVal : L"Playback device";
    PropVariantClear(&name);
    return label;
}

class WasapiLoopback final : public DesktopAudioCapture {
public:
    WasapiLoopback(const std::wstring& id, int rate, int channels)
        : rate_(rate), channels_(channels), captureChannels_(channels) {
        const auto devices = audioDevices();
        ComPtr<IMMDevice> device;
        if (id.empty()) {
            requireAudio(devices->GetDefaultAudioEndpoint(eRender, eMultimedia, device.GetAddressOf()),
                         "No default playback device is available");
        } else {
            requireAudio(devices->GetDevice(id.c_str(), device.GetAddressOf()),
                         "The selected playback device is unavailable");
        }
        requireAudio(device->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr,
                                      reinterpret_cast<void**>(client_.GetAddressOf())),
                     "Could not open the selected playback device");
        if (channels == 2) {
            WAVEFORMATEX* raw = nullptr;
            requireAudio(client_->GetMixFormat(&raw), "Could not read the playback format");
            const std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> format(raw, CoTaskMemFree);
            if (format->nChannels != 2)
                throw std::runtime_error("SDR I/Q (IF) loopback requires a stereo playback device carrying I and Q.");
        }
        initialize();
    }

    WasapiLoopback(Handle process, int rate, int channels)
        : process_(std::move(process)), rate_(rate), channels_(channels), captureChannels_(2) {
        ComPtr<ProcessActivation> activation;
        activation.Attach(new ProcessActivation(GetProcessId(process_.get())));
        client_ = activation->open();
        // The process loopback virtual device requires event-driven initialization.
        packetReady_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!packetReady_) throw std::runtime_error("Could not create the application audio packet event.");
        initialize();
    }

    ~WasapiLoopback() override { client_->Stop(); }

    std::size_t read(std::int16_t* output, std::size_t frames) override {
        if (process_ && WaitForSingleObject(process_.get(), 0) != WAIT_TIMEOUT)
            throw std::runtime_error("The selected playback application closed. Restart it and start capture again.");
        if (offset_ == buffered_ && !readPacket()) return readSilence(output, frames);
        const auto count = std::min(frames, buffered_ - offset_);
        const auto* samples = samples_.data() + offset_ * captureChannels_;
        if (channels_ == captureChannels_) {
            std::copy_n(samples, count * channels_, output);
        } else {
            // Process loopback can drop the right channel when asked for mono PCM.
            for (std::size_t i = 0; i < count; ++i)
                output[i] = static_cast<std::int16_t>((static_cast<int>(samples[2 * i]) + samples[2 * i + 1]) / 2);
        }
        offset_ += count;
        silenceCursor_ = Clock::now();
        fillingSilence_ = false;
        return count;
    }

private:
    void initialize() {
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = static_cast<WORD>(captureChannels_);
        format.nSamplesPerSec = rate_;
        format.wBitsPerSample = 16;
        format.nBlockAlign = format.nChannels * sizeof(std::int16_t);
        format.nAvgBytesPerSec = rate_ * format.nBlockAlign;
        // Timer-driven capture works on Windows versions before event-driven loopback was added.
        const DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                            (packetReady_ ? AUDCLNT_STREAMFLAGS_EVENTCALLBACK : AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY);
        const REFERENCE_TIME bufferDuration = packetReady_ ? 0 : 1'000'000; // 100 ms in 100 ns units
        requireAudio(client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufferDuration, 0, &format, nullptr),
                     "Could not initialize playback loopback");
        if (packetReady_)
            requireAudio(client_->SetEventHandle(packetReady_.get()), "Could not register the application audio event");
        requireAudio(client_->GetService(IID_PPV_ARGS(capture_.GetAddressOf())),
                     "Could not open the desktop audio capture stream");
        UINT32 capacity = 0;
        requireAudio(client_->GetBufferSize(&capacity), "Could not read the desktop audio buffer size");
        samples_.resize(static_cast<std::size_t>(capacity) * captureChannels_);
        requireAudio(client_->Start(), "Could not start desktop audio capture");
        silenceCursor_ = Clock::now();
    }

    bool readPacket() {
        UINT32 queued = 0;
        requireAudio(capture_->GetNextPacketSize(&queued), "The desktop audio stream became unavailable");
        if (!queued) return false;
        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD flags = 0;
        requireAudio(capture_->GetBuffer(&data, &frames, &flags, nullptr, nullptr),
                     "Could not read desktop audio");
        if (!frames) return false;
        const auto count = static_cast<std::size_t>(frames) * captureChannels_;
        if (count > samples_.size()) {
            capture_->ReleaseBuffer(frames);
            throw std::runtime_error("Windows returned an oversized desktop audio packet.");
        }
        if (flags & AUDCLNT_BUFFERFLAGS_SILENT) std::fill_n(samples_.data(), count, 0);
        else std::memcpy(samples_.data(), data, count * sizeof(std::int16_t));
        requireAudio(capture_->ReleaseBuffer(frames), "Could not release the desktop audio packet");
        offset_ = 0;
        buffered_ = frames;
        return true;
    }

    std::size_t readSilence(std::int16_t* output, std::size_t frames) {
        // Windows can stop delivering packets when nothing is playing.
        // Give normal packet bursts time to arrive before advancing with silence.
        using AudioTime = std::chrono::duration<double>;
        const auto elapsed = Clock::now() - silenceCursor_;
        if (!fillingSilence_ && elapsed < std::chrono::milliseconds(60)) return 0;
        const auto due = std::clamp(AudioTime(elapsed).count() * rate_, 0.0, static_cast<double>(frames));
        const auto count = static_cast<std::size_t>(due);
        silenceCursor_ += std::chrono::duration_cast<Clock::duration>(AudioTime(static_cast<double>(count) / rate_));
        fillingSilence_ = true;
        std::fill_n(output, count * channels_, 0);
        return count;
    }

    Apartment apartment_;
    Handle process_;
    Handle packetReady_;
    ComPtr<IAudioClient> client_;
    ComPtr<IAudioCaptureClient> capture_;
    const int rate_, channels_, captureChannels_;
    std::vector<std::int16_t> samples_;
    std::size_t offset_ = 0, buffered_ = 0;
    Clock::time_point silenceCursor_;
    bool fillingSilence_ = false;
};
}

bool desktopAudioAvailable() { return true; }

std::vector<PlaybackDevice> desktopAudioOutputs() {
    const Apartment apartment;
    const auto devices = audioDevices();
    ComPtr<IMMDeviceCollection> outputs;
    requireAudio(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, outputs.GetAddressOf()),
                 "Could not list playback devices");
    UINT count = 0;
    requireAudio(outputs->GetCount(&count), "Could not read the playback device list");
    std::vector<PlaybackDevice> result;
    result.reserve(count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (FAILED(outputs->Item(i, device.GetAddressOf()))) continue;
        LPWSTR raw = nullptr;
        if (FAILED(device->GetId(&raw))) continue;
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> id(raw, CoTaskMemFree);
        result.push_back({id.get(), deviceName(*device.Get())});
    }
    return result;
}

std::unique_ptr<DesktopAudioCapture> openDesktopAudio(const std::wstring& id, int rate, int channels) {
    return std::make_unique<WasapiLoopback>(id, rate, channels);
}

bool applicationAudioAvailable() { return processActivation() != nullptr; }

std::vector<PlaybackDevice> applicationAudioSources() {
    std::vector<PlaybackDevice> sources;
    for (const auto& app : applicationWindows()) {
        if (std::any_of(sources.begin(), sources.end(), [&](const auto& source) { return samePath(source.id, app.path); }))
            continue;
        sources.push_back({app.path, app.path.substr(app.path.find_last_of(L'\\') + 1)});
    }
    std::sort(sources.begin(), sources.end(), [](const auto& a, const auto& b) {
        return a.name == b.name ? a.id < b.id : a.name < b.name;
    });
    return sources;
}

std::unique_ptr<DesktopAudioCapture> openApplicationAudio(const std::wstring& executable, int rate, int channels) {
    if (!applicationAudioAvailable())
        throw std::runtime_error("Application audio capture requires Windows build 20348 or later.");
    DWORD pid = 0;
    for (const auto& app : applicationWindows()) {
        if (!samePath(app.path, executable)) continue;
        if (pid) throw std::runtime_error("More than one instance of the selected application is running.");
        pid = app.pid;
    }
    Handle process(pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid) : nullptr);
    if (!process || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
        throw std::runtime_error("Open a window in the selected playback application before starting capture.");
    std::wstring path(32768, L'\0');
    DWORD size = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process.get(), 0, path.data(), &size) || !samePath(path, executable))
        throw std::runtime_error("The selected playback application changed. Start capture again.");
    return std::make_unique<WasapiLoopback>(std::move(process), rate, channels);
}

#else

bool applicationAudioAvailable() { return false; }
std::vector<PlaybackDevice> applicationAudioSources() { return {}; }
std::unique_ptr<DesktopAudioCapture> openApplicationAudio(const std::wstring&, int, int) {
    throw std::runtime_error("Application audio capture is unavailable on this platform.");
}

#endif

#if !defined(_WIN32) && !defined(__linux__)

bool desktopAudioAvailable() { return false; }
std::vector<PlaybackDevice> desktopAudioOutputs() { return {}; }
std::unique_ptr<DesktopAudioCapture> openDesktopAudio(const std::wstring&, int, int) {
    throw std::runtime_error("Select a monitor or virtual loopback device as a recording input on this platform.");
}

#endif
