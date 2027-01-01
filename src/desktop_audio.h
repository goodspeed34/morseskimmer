// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct PlaybackDevice {
    std::wstring id, name;
};

struct CaptureSpectrum {
    std::int64_t centerHz = 0;
    int sampleRate = 0;

    bool operator!=(const CaptureSpectrum& other) const {
        return centerHz != other.centerHz || sampleRate != other.sampleRate;
    }
};

class DesktopAudioCapture {
public:
    virtual ~DesktopAudioCapture() = default;
    virtual std::size_t read(std::int16_t* output, std::size_t frames) = 0;
    virtual CaptureSpectrum spectrumInfo() { return {}; }
};

// An SDR that Morse Skimmer tunes itself. It connects in the background: call service() regularly, which throws its errors.
class TunableCapture : public DesktopAudioCapture {
public:
    virtual void service() = 0;
    virtual bool ready() const = 0;
    virtual bool canTune(std::int64_t hz) const = 0;
    virtual void requestFrequency(std::int64_t hz) = 0;
};

bool desktopAudioAvailable();
std::vector<PlaybackDevice> desktopAudioOutputs();
std::unique_ptr<DesktopAudioCapture> openDesktopAudio(const std::wstring& outputId, int rate, int channels);

bool applicationAudioAvailable();
std::vector<PlaybackDevice> applicationAudioSources();
std::unique_ptr<DesktopAudioCapture> openApplicationAudio(const std::wstring& executable, int rate, int channels);
