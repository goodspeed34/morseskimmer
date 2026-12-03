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
#include <chrono>
#include <cstring>
#include <sstream>

namespace {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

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
    WasapiLoopback(const std::wstring& id, int rate, int channels) : rate_(rate), channels_(channels) {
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
                throw std::runtime_error("SoftRock loopback requires a stereo playback device carrying I and Q.");
        }
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = static_cast<WORD>(channels);
        format.nSamplesPerSec = rate;
        format.wBitsPerSample = 16;
        format.nBlockAlign = format.nChannels * sizeof(std::int16_t);
        format.nAvgBytesPerSec = rate * format.nBlockAlign;
        // Timer-driven capture works on Windows versions before event-driven loopback was added.
        constexpr DWORD flags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        constexpr REFERENCE_TIME bufferDuration = 1'000'000; // 100 ms in 100 ns units
        requireAudio(client_->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, bufferDuration, 0, &format, nullptr),
                     "Could not start loopback on the selected playback device");
        requireAudio(client_->GetService(IID_PPV_ARGS(capture_.GetAddressOf())),
                     "Could not open the desktop audio capture stream");
        UINT32 capacity = 0;
        requireAudio(client_->GetBufferSize(&capacity), "Could not read the desktop audio buffer size");
        samples_.resize(static_cast<std::size_t>(capacity) * channels_);
        requireAudio(client_->Start(), "Could not start desktop audio capture");
        silenceCursor_ = Clock::now();
    }

    ~WasapiLoopback() override { client_->Stop(); }

    std::size_t read(std::int16_t* output, std::size_t frames) override {
        if (offset_ == buffered_ && !readPacket()) return readSilence(output, frames);
        const auto count = std::min(frames, buffered_ - offset_);
        std::copy_n(samples_.data() + offset_ * channels_, count * channels_, output);
        offset_ += count;
        silenceCursor_ = Clock::now();
        fillingSilence_ = false;
        return count;
    }

private:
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
        const auto count = static_cast<std::size_t>(frames) * channels_;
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
    ComPtr<IAudioClient> client_;
    ComPtr<IAudioCaptureClient> capture_;
    const int rate_, channels_;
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

#elif !defined(__linux__)

bool desktopAudioAvailable() { return false; }
std::vector<PlaybackDevice> desktopAudioOutputs() { return {}; }
std::unique_ptr<DesktopAudioCapture> openDesktopAudio(const std::wstring&, int, int) {
    throw std::runtime_error("Select a monitor or virtual loopback device as a recording input on this platform.");
}

#endif
