// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "desktop_audio.h"

struct SpyServerSettings {
    std::string host = "127.0.0.1";
    unsigned short port = 5555;
    std::uint32_t centerHz = 0;
};

constexpr int maxSpyServerSampleRate = 384000;
constexpr std::int64_t maxSpyServerFrequency = 4294967295LL;

class SpyServerCapture final : public TunableCapture {
public:
    explicit SpyServerCapture(const SpyServerSettings& settings);
    ~SpyServerCapture() override;

    void service() override;
    bool ready() const override;
    bool canTune(std::int64_t hz) const override;
    void requestFrequency(std::int64_t hz) override;
    CaptureSpectrum spectrumInfo() override;
    std::size_t read(std::int16_t* output, std::size_t frames) override;

private:
    struct Session;
    std::unique_ptr<Session> session_;
};
