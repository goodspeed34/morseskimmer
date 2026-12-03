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

class DesktopAudioCapture {
public:
    virtual ~DesktopAudioCapture() = default;
    virtual std::size_t read(std::int16_t* output, std::size_t frames) = 0;
    virtual std::int64_t centerFrequency() { return 0; }
};

bool desktopAudioAvailable();
std::vector<PlaybackDevice> desktopAudioOutputs();
std::unique_ptr<DesktopAudioCapture> openDesktopAudio(const std::wstring& outputId, int rate, int channels);

bool applicationAudioAvailable();
std::vector<PlaybackDevice> applicationAudioSources();
std::unique_ptr<DesktopAudioCapture> openApplicationAudio(const std::wstring& executable, int rate, int channels);
