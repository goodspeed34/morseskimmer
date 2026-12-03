// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "desktop_audio.h"

#include <fftw3.h>
#include <morsedec.h>
#include <portaudio.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

constexpr int decoderCapacity = 32;
enum class ReceiverMode { Audio, SoftRock };

struct ReceiverBand {
    int low, high, tick;
};

constexpr ReceiverBand receiverBand(ReceiverMode mode) {
    return mode == ReceiverMode::SoftRock ? ReceiverBand{-12000, 12000, 4000}
                                         : ReceiverBand{100, 3000, 500};
}

struct DecodedCall {
    std::wstring word;
    int clearCopies;
    bool cq;
    bool de = false;
};

struct CallsignSpan {
    std::size_t start, length;

    bool operator==(const CallsignSpan& other) const {
        return start == other.start && length == other.length;
    }
};

struct Channel {
    std::uint64_t id;
    int hz;
    int wpm;
    std::wstring text;
    std::wstring callsigns;
    std::wstring verifiedCalls;
    std::wstring allCalls;
    std::wstring qrl;
    bool report = false;
    morsedec_state state = MORSEDEC_STATE_NONE;
    std::vector<DecodedCall> decodedCalls{};
    int snr = 0;
    std::uint32_t labelColor = 0x19363c;
    std::vector<CallsignSpan> callsignSpans{};
};

void decodeChannelText(Channel& channel, const morsedec_character* characters, std::size_t count);

struct AudioInput {
    int index;
    std::string name;
    int channels;
};

std::vector<AudioInput> audioInputs();

class Receiver {
public:
    using Spectrum = std::array<float, 512>;
    ~Receiver();
    bool running() const { return input_ != nullptr || playback_ != nullptr; }
    using DecodeRange = std::optional<std::pair<int, int>>;
    void start(int device, ReceiverMode mode, DecodeRange range, int capacity,
               const std::optional<std::wstring>& playbackId = std::nullopt);
    bool configureDecoder(DecodeRange range, int capacity);
    void stop();
    void reset();
    void resetDecoders();
    void setDecoding(bool enabled);
    bool poll();
    std::vector<Channel> channels() const;
    const Spectrum& spectrum() const { return spectrum_; }
    const std::vector<Spectrum>& spectrumFrames() const { return frames_; }

private:
    static constexpr int sampleRate = 48000;
    static constexpr int fftSize = 4096;
    static constexpr int displayHop = 512;
    PaStream* input_ = nullptr;
    std::unique_ptr<DesktopAudioCapture> playback_;
    morsedec_decoder_t* decoder_ = nullptr;
    fftwf_plan transform_ = nullptr;
    ReceiverMode mode_ = ReceiverMode::Audio;
    DecodeRange range_;
    int capacity_ = decoderCapacity;
    std::array<float, fftSize * 2> fftInput_{};
    std::array<fftwf_complex, fftSize> fftOutput_{};
    std::array<float, fftSize> window_{};
    Spectrum spectrum_{};
    std::array<std::int16_t, fftSize * 2> fftHistory_{};
    std::size_t historyCount_ = 0;
    std::vector<Spectrum> frames_;
    bool decoding_ = true;
    void analyze(const std::int16_t* samples, std::size_t frames, std::size_t channels);
};
