// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <windows.h>
#include <mmsystem.h>
#include <fftw3.h>
#include <morsedec.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

constexpr int decoderCapacity = 32;
enum class ReceiverMode { Audio, SoftRock };

struct ReceiverBand {
    int low, high, tick;
};

constexpr ReceiverBand receiverBand(ReceiverMode mode) {
    return mode == ReceiverMode::SoftRock ? ReceiverBand{-12000, 12000, 4000}
                                         : ReceiverBand{200, 3000, 500};
}

struct Channel {
    std::uint64_t id;
    int hz;
    int wpm;
    std::wstring text;
    std::wstring callsigns;
};

class Receiver {
public:
    using Spectrum = std::array<float, 256>;
    ~Receiver();
    bool running() const { return input_ != nullptr; }
    void start(UINT device, ReceiverMode mode);
    void stop();
    void reset();
    bool poll();
    std::vector<Channel> channels() const;
    const Spectrum& spectrum() const { return spectrum_; }

private:
    static constexpr int sampleRate = 48000;
    static constexpr int blockSize = 4096;
    struct Buffer {
        WAVEHDR header{};
        std::array<std::int16_t, blockSize * 2> samples{};
    };
    HWAVEIN input_ = nullptr;
    morsedec_decoder_t* decoder_ = nullptr;
    fftwf_plan transform_ = nullptr;
    std::array<Buffer, 6> buffers_;
    std::size_t next_ = 0;
    ReceiverMode mode_ = ReceiverMode::Audio;
    std::array<float, blockSize * 2> fftInput_{};
    std::array<fftwf_complex, blockSize> fftOutput_{};
    std::array<float, blockSize> window_{};
    Spectrum spectrum_{};
};
