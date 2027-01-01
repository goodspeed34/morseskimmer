// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "decoder.h"
#include "desktop_audio.h"
#include "soapy_sdr.h"
#include "spy_server.h"
#include "tci.h"

#include <fftw3.h>
#include <portaudio.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

constexpr int decoderCapacity = 32;
enum class ReceiverMode { Audio, SdrIq, SdrConsole, TciAf, TciIq, SpyServer, SoapySdr };

constexpr bool isAudioMode(ReceiverMode mode) {
    return mode == ReceiverMode::Audio || mode == ReceiverMode::TciAf;
}

constexpr bool isTciMode(ReceiverMode mode) {
    return mode == ReceiverMode::TciAf || mode == ReceiverMode::TciIq;
}

// SDRs that Morse Skimmer tunes without CAT.
constexpr bool isTunableSdr(ReceiverMode mode) {
    return mode == ReceiverMode::SpyServer || mode == ReceiverMode::SoapySdr;
}

constexpr bool isServerTuned(ReceiverMode mode) {
    return isTciMode(mode) || isTunableSdr(mode);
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
    if (mode == ReceiverMode::SpyServer) return rate >= 8000 && rate <= maxSpyServerSampleRate;
    if (mode == ReceiverMode::SoapySdr) return rate >= minSoapySdrSampleRate && rate <= maxSoapySdrSampleRate;
    return std::find(audioSampleRates.begin(), audioSampleRates.end(), rate) != audioSampleRates.end();
}

struct ReceiverBand {
    int low, high, tick;
    bool operator!=(const ReceiverBand& other) const {
        return low != other.low || high != other.high || tick != other.tick;
    }
};

struct WaterfallBins {
    int first = 0;
    int count = 0;
    double hzPerBin = 0;
};

struct WaterfallRange {
    double low, high;
};

constexpr ReceiverBand receiverBand(ReceiverMode mode, int bandwidth = defaultAudioSampleRate) {
    if (isAudioMode(mode)) return {100, 3000, 500};
    const int half = bandwidth / 2;
    const int minimumTick = (bandwidth - 1) / 10 + 1;
    int unit = 1000;
    while (minimumTick > 5 * unit) unit *= 10;
    const int tick = minimumTick <= unit ? unit : minimumTick <= 2 * unit ? 2 * unit : 5 * unit;
    return {-half, half, tick};
}

struct DecodedCall {
    std::wstring word;
    int clearCopies;
    bool cq;
    bool de = false;
    std::uint64_t lastClearOrdinal = 0;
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
    std::optional<int> snr{};
    std::uint32_t labelColor = 0x19363c;
    std::vector<CallsignSpan> callsignSpans{};
    std::wstring latestConfidentCall{};
};

inline constexpr bool defaultContextualCq = false;
void decodeChannelText(Channel& channel, const morsedec_character* characters, std::size_t count,
                       bool contextualCq = defaultContextualCq);

// Only the text-derived fields are reusable. Frequency, state, speed and
// signal level are read from the decoder on every refresh.
class ChannelTextCache {
public:
    const Channel& read(const morsedec_character* characters, std::size_t count, bool contextualCq);

private:
    std::vector<morsedec_character> characters_;
    Channel parsed_{};
    bool contextualCq_ = false;
};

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
    TunableCapture* tunableSdr() const { return dynamic_cast<TunableCapture*>(playback_.get()); }
    CaptureSpectrum spectrumInfo() { return playback_ ? playback_->spectrumInfo() : CaptureSpectrum{}; }
    ReceiverBand band() const { return receiverBand(mode_, sampleRate_); }
    void updateCaptureSpectrum(CaptureSpectrum info);
    // Takes effect at the next configureDecoder() or start().
    void setDecoderEngine(DecoderEngine engine) { selectedEngine_ = engine; }
    bool configureDecoder(DecodeRange range, int capacity, std::int64_t shiftHz = 0);
    void stop();
    void reset();
    void resetDecoders();
    std::uint64_t pinDecoder(int hz);
    void unpinDecoder();
    std::uint64_t decoderGeneration() const { return decoderGeneration_; }
    void setDecoding(bool enabled);
    void setInputGainDb(int db);
    // With a UI budget, yield between blocks and leave unread samples queued.
    bool poll(std::optional<std::chrono::milliseconds> budget = {});
    InputLevel inputLevel() const { return inputLevel_; }
    std::vector<Channel> channels(bool contextualCq = defaultContextualCq) const;
    const Spectrum& spectrum() const { return spectrum_; }
    const std::vector<Spectrum>& spectrumFrames() const { return frames_; }
    void setWaterfallRange(WaterfallRange range);
    void setWaterfallAutoLevel(bool enabled);
    WaterfallBins waterfallBins() const { return waterfallBins_; }
    const std::vector<std::uint8_t>& waterfallFrames() const { return waterfallFrames_; }

private:
    mutable std::unordered_map<std::uint64_t, ChannelTextCache> textCache_;
    static constexpr int defaultFftSize = 4096;
    static constexpr int defaultDisplayHop = 512;
    PaStream* input_ = nullptr;
    std::unique_ptr<DesktopAudioCapture> playback_;
    std::unique_ptr<CwDecoder> decoder_;
    DecoderEngine selectedEngine_ = DecoderEngine::Vail, engine_ = selectedEngine_;
    std::uint64_t decoderGeneration_ = 0;
    fftwf_plan transform_ = nullptr;
    ReceiverMode mode_ = ReceiverMode::Audio;
    DecodeRange range_;
    int capacity_ = decoderCapacity;
    int sampleRate_ = defaultAudioSampleRate;
    int fftSize_ = defaultFftSize;
    int displayHop_ = defaultDisplayHop;
    std::vector<float> fftInput_, fftOutput_, window_;
    Spectrum spectrum_{};
    std::optional<WaterfallRange> waterfallRange_;
    std::optional<float> waterfallFloorDb_;
    bool waterfallAutoLevel_ = true;
    WaterfallBins captureBins_, waterfallBins_;
    std::vector<std::uint8_t> waterfallFrames_;
    InputLevel inputLevel_;
    float inputGain_ = 1.0f;
    std::vector<std::int16_t> sampleBlock_, fftHistory_;
    std::size_t historyCount_ = 0;
    std::vector<Spectrum> frames_;
    bool decoding_ = true;
    void clearSpectrum();
    void configureSpectrum(int sampleRate);
    void updateWaterfallBins();
    void analyze(const std::int16_t* samples, std::size_t frames, std::size_t channels);
};
