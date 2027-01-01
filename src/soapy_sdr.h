// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "desktop_audio.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

struct SoapySdrSettings {
    std::string device; // SoapySDR arguments such as "driver=sdrplay". Empty takes the first device.
    int sampleRate = 96000;
    std::int64_t centerHz = 14050000;
    std::string antenna; // Empty keeps the driver's default.
    std::string gain;    // Empty is automatic. Otherwise dB, or elements such as "IFGR=40, RFGR=4".
    std::string options; // Driver settings such as "rfnotch_ctrl=true".
    double ppm = 0;      // How fast the device's oscillator runs.
};

struct SoapySdrDevice {
    std::string arguments, label;
};

inline constexpr std::array soapySdrSampleRates{48000, 96000, 192000, 384000};
constexpr int minSoapySdrSampleRate = 8000, maxSoapySdrSampleRate = 384000;

bool soapySdrAvailable();
std::vector<SoapySdrDevice> soapySdrDevices();
// Opens the device on a background thread. ready() turns true once samples arrive.
std::unique_ptr<TunableCapture> openSoapySdr(const SoapySdrSettings& settings);

struct SoapySdrRate {
    double hardwareRate = 0;
    int decimation = 0; // 0 when the device has no usable rate.
};

struct SoapySdrRateRange {
    double low, high, step = 0;
};

// Chooses a device rate and an integer decimation for the wanted output rate.
SoapySdrRate chooseSoapySdrRate(const std::vector<SoapySdrRateRange>& ranges, int wanted);

// Low-pass filters interleaved I/Q and keeps one sample in every factor.
class IqDecimator {
public:
    // quarter: +1 or -1 when the wanted center is a quarter of the input rate above or below the input's.
    IqDecimator(int factor, int quarter);
    void process(const float* iq, std::size_t frames, std::vector<float>& out);
    void reset();

private:
    int factor_, quarter_;
    unsigned phase_ = 0;
    std::vector<float> taps_, re_, im_;
    std::size_t next_ = 0; // Where the next output's window starts.
};
