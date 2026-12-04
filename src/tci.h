// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "desktop_audio.h"

#include <array>

inline constexpr std::array tciIqSampleRates{48000, 96000, 192000, 384000};
inline constexpr std::array tciAfSampleRates{8000, 12000, 24000, 48000};
inline constexpr bool supportsTciIqCaptureRate(unsigned rate) {
    return rate >= 8000 && rate <= static_cast<unsigned>(tciIqSampleRates.back());
}

struct TciEndpoint {
    std::string host = "127.0.0.1";
    unsigned short port = 40001;
};

struct TciSettings : TciEndpoint {
    int receiver = 0;
    int afSampleRate = tciAfSampleRates.back();
    int iqSampleRate = tciIqSampleRates.front();
};

class TciSession;

class TciCapture final : public DesktopAudioCapture {
public:
    TciCapture(const TciSettings& settings, bool iq);
    ~TciCapture() override;

    void service();
    bool ready() const;
    std::size_t read(std::int16_t* output, std::size_t frames) override;
    std::int64_t centerFrequency() const;
    std::int64_t dialFrequency() const;
    int sampleRate() const;
    const std::string& modulation() const;
    std::uint64_t tuningRevision() const;
    void requestFrequency(std::int64_t hz);
    void sendSpot(const std::string& call, std::int64_t hz, int snr, int wpm, bool cq, bool de);

private:
    std::unique_ptr<TciSession> session_;
};

class TciSpotClient {
public:
    explicit TciSpotClient(const TciEndpoint& endpoint);
    ~TciSpotClient();

    void service();
    bool ready() const;
    void sendSpot(const std::string& call, std::int64_t hz, int snr, int wpm, bool cq, bool de);

private:
    std::unique_ptr<TciSession> session_;
};
