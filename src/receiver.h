// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "desktop_audio.h"
#include "tci.h"

#include <fftw3.h>
#include <morsedec.h>
#include <portaudio.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

constexpr int decoderCapacity = 32;
enum class ReceiverMode { Audio, SdrIq, SdrConsole, TciAf, TciIq };

constexpr bool isAudioMode(ReceiverMode mode) {
    return mode == ReceiverMode::Audio || mode == ReceiverMode::TciAf;
}

constexpr bool isTciMode(ReceiverMode mode) {
    return mode == ReceiverMode::TciAf || mode == ReceiverMode::TciIq;
}

constexpr bool isLocalMode(ReceiverMode mode) {
    return mode == ReceiverMode::Audio || mode == ReceiverMode::SdrIq;
}

enum class AudioSource { Recording, Desktop, Application };

inline constexpr int defaultAudioSampleRate = 48000;
inline constexpr std::array audioSampleRates{
    8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, defaultAudioSampleRate, 88200, 96000, 176400, 192000
};

inline bool supportsSampleRate(ReceiverMode mode, long rate) {
    if (mode == ReceiverMode::TciAf)
        return std::find(tciAfSampleRates.begin(), tciAfSampleRates.end(), rate) != tciAfSampleRates.end();
    if (mode == ReceiverMode::TciIq)
        return std::find(tciIqSampleRates.begin(), tciIqSampleRates.end(), rate) != tciIqSampleRates.end();
    return (isAudioMode(mode) || rate >= 32000) &&
           std::find(audioSampleRates.begin(), audioSampleRates.end(), rate) != audioSampleRates.end();
}

struct ReceiverBand {
    int low, high, tick;
};

constexpr ReceiverBand receiverBand(ReceiverMode mode) {
    return isAudioMode(mode) ? ReceiverBand{100, 3000, 500}
                                       : ReceiverBand{-12000, 12000, 4000};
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
    struct InputLevel {
        int peak = 0;
        bool clipped = false;
    };
    static constexpr int minInputGainDb = -30, maxInputGainDb = 30;
    ~Receiver();
    bool running() const { return input_ != nullptr || playback_ != nullptr; }
    using DecodeRange = std::optional<std::pair<int, int>>;
    void start(int device, ReceiverMode mode, DecodeRange range, int capacity,
               AudioSource source = AudioSource::Recording, const std::wstring& playbackId = {},
               int sampleRate = defaultAudioSampleRate, std::unique_ptr<DesktopAudioCapture> stream = {});
    TciCapture* tci() const { return dynamic_cast<TciCapture*>(playback_.get()); }
    std::int64_t centerFrequency() { return playback_ ? playback_->centerFrequency() : 0; }
    bool configureDecoder(DecodeRange range, int capacity);
    void stop();
    void reset();
    void resetDecoders();
    void setDecoding(bool enabled);
    void setInputGainDb(int db);
    bool poll();
    InputLevel inputLevel() const { return inputLevel_; }
    std::vector<Channel> channels() const;
    const Spectrum& spectrum() const { return spectrum_; }
    const std::vector<Spectrum>& spectrumFrames() const { return frames_; }

private:
    static constexpr int defaultFftSize = 4096;
    static constexpr int defaultDisplayHop = 512;
    static constexpr int maxFftSize = defaultFftSize * tciIqSampleRates.back() / defaultAudioSampleRate;
    static constexpr int maxDisplayHop = defaultDisplayHop * tciIqSampleRates.back() / defaultAudioSampleRate;
    PaStream* input_ = nullptr;
    std::unique_ptr<DesktopAudioCapture> playback_;
    morsedec_decoder_t* decoder_ = nullptr;
    fftwf_plan transform_ = nullptr;
    ReceiverMode mode_ = ReceiverMode::Audio;
    DecodeRange range_;
    int capacity_ = decoderCapacity;
    int sampleRate_ = defaultAudioSampleRate;
    int fftSize_ = defaultFftSize;
    int displayHop_ = defaultDisplayHop;
    std::array<float, maxFftSize * 2> fftInput_{};
    std::array<fftwf_complex, maxFftSize> fftOutput_{};
    std::array<float, maxFftSize> window_{};
    Spectrum spectrum_{};
    InputLevel inputLevel_;
    float inputGain_ = 1.0f;
    std::array<std::int16_t, maxFftSize * 2> fftHistory_{};
    std::size_t historyCount_ = 0;
    std::vector<Spectrum> frames_;
    bool decoding_ = true;
    void analyze(const std::int16_t* samples, std::size_t frames, std::size_t channels);
};
