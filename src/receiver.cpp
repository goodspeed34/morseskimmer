// SPDX-License-Identifier: GPL-3.0-or-later
#include "receiver.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace {
void requireAudio(PaError result) {
    if (result < 0) throw std::runtime_error(Pa_GetErrorText(result));
}

void initializeAudio() {
    struct Runtime {
        Runtime() { requireAudio(Pa_Initialize()); }
        ~Runtime() { Pa_Terminate(); }
    };
    static const Runtime runtime;
}
}

std::vector<AudioInput> audioInputs() {
    initializeAudio();
    const auto count = Pa_GetDeviceCount();
    requireAudio(count);
    std::vector<AudioInput> inputs;
    for (int i = 0; i < count; ++i) {
        const auto* device = Pa_GetDeviceInfo(i);
        if (!device || device->maxInputChannels == 0) continue;
        const auto* host = Pa_GetHostApiInfo(device->hostApi);
        inputs.push_back({i, std::string(host->name) + ": " + device->name, device->maxInputChannels});
    }
    return inputs;
}

Receiver::~Receiver() { stop(); }

void Receiver::setDecoding(bool enabled) {
    if (decoding_ == enabled) return;
    resetDecoders();
    decoding_ = enabled;
}

void Receiver::setInputGainDb(int db) {
    inputGain_ = std::pow(10.0f, std::clamp(db, minInputGainDb, maxInputGainDb) / 20.0f);
}

void Receiver::reset() {
    resetDecoders();
    clearSpectrum();
}

void Receiver::clearSpectrum() {
    spectrum_.fill(0);
    inputLevel_ = {};
    historyCount_ = 0;
    frames_.clear();
    waterfallFrames_.clear();
    waterfallFloorDb_.reset();
}

void Receiver::resetDecoders() {
    if (decoder_ && !md_reset(decoder_))
        throw std::runtime_error("libmorsedec could not reset the decode session.");
    ++decoderGeneration_;
}

std::uint64_t Receiver::pinDecoder(int hz) {
    if (!decoder_ || !decoding_ || !range_ || hz < range_->first || hz >= range_->second ||
        !md_pin_frequency(decoder_, static_cast<float>(hz))) return 0;
    const auto count = md_get_channel_count(decoder_);
    for (std::size_t i = 0; i < count; ++i) {
        morsedec_channel channel;
        if (md_get_channel(decoder_, i, &channel) &&
            (channel.state == MORSEDEC_STATE_LOCKED_PAUSE || channel.state == MORSEDEC_STATE_LOCKED_DECODING))
            return channel.id;
    }
    return 0;
}

void Receiver::unpinDecoder() {
    if (decoder_) md_unpin_frequency(decoder_);
}

bool Receiver::configureDecoder(DecodeRange range, int capacity, std::int64_t shiftHz) {
    const bool canShift = shiftHz && !isAudioMode(mode_) && range && range_ &&
                          decoder_ && capacity == capacity_ &&
                          range_->first + shiftHz < range->second &&
                          range_->second + shiftHz > range->first;
    if (!canShift && range == range_ && capacity == capacity_) return false;
    morsedec_decoder_t* replacement = nullptr;
    if (range) {
        morsedec_config config;
        md_config_init(&config);
        config.sample_rate = sampleRate_;
        config.fft_size = 2 * std::lround(sampleRate_ * 0.064);
        // libmorsedec needs ten FFT bins on either side of a carrier for
        // tracking and noise measurement. Include those guard bins outside the
        // requested passband so signals at its edges can be detected.
        const float guard = 12.0f * sampleRate_ / config.fft_size;
        const float lowest = isAudioMode(mode_) ? 0.0f : -sampleRate_ / 2.0f;
        config.min_frequency = std::max(lowest, range->first - guard);
        config.max_frequency = std::min(sampleRate_ / 2.0f, range->second + guard);
        config.max_channels = capacity;
        if (canShift) {
            if (!md_retune_iq(decoder_, static_cast<double>(shiftHz), config.min_frequency, config.max_frequency))
                throw std::runtime_error("Could not shift libmorsedec to the new I/Q center.");
            range_ = range;
            clearSpectrum();
            return true;
        }
        replacement = isAudioMode(mode_) ? md_new(&config) : md_new_iq(&config);
        if (!replacement) throw std::runtime_error("Could not initialize libmorsedec for the selected decoder range.");
    }
    if (decoder_) md_delete(decoder_);
    decoder_ = replacement;
    ++decoderGeneration_;
    range_ = range;
    capacity_ = capacity;
    return true;
}

void Receiver::configureSpectrum(int sampleRate) {
    // Keep the FFT window close to its original duration using a power-of-two length.
    const auto target = static_cast<std::int64_t>(defaultFftSize) * sampleRate / defaultAudioSampleRate;
    int size = 1;
    while (target > size * 3 / 2) size *= 2;
    const bool iq = !isAudioMode(mode_);
    const std::size_t channels = iq ? 2 : 1;
    const int hop = (static_cast<std::int64_t>(sampleRate) * defaultDisplayHop + defaultAudioSampleRate / 2) /
                    defaultAudioSampleRate;
    std::vector<float> fftInput(size * channels), fftOutput(static_cast<std::size_t>(size) * 2), window(size);
    std::vector<std::int16_t> input(hop * channels), history(size * channels);
    auto* complexOutput = reinterpret_cast<fftwf_complex*>(fftOutput.data());
    auto plan = iq ? fftwf_plan_dft_1d(size, reinterpret_cast<fftwf_complex*>(fftInput.data()),
                                      complexOutput, FFTW_FORWARD, FFTW_ESTIMATE)
                   : fftwf_plan_dft_r2c_1d(size, fftInput.data(), complexOutput, FFTW_ESTIMATE);
    if (!plan) throw std::runtime_error("Could not initialize the waterfall FFT.");
    if (transform_) fftwf_destroy_plan(transform_);
    transform_ = plan;
    fftInput_ = std::move(fftInput);
    fftOutput_ = std::move(fftOutput);
    window_ = std::move(window);
    sampleBlock_ = std::move(input);
    fftHistory_ = std::move(history);
    fftSize_ = size;
    sampleRate_ = sampleRate;
    waterfallFloorDb_.reset();
    displayHop_ = hop;
    const double hzPerBin = static_cast<double>(sampleRate) / size;
    if (iq) {
        captureBins_ = {-size / 2, size, hzPerBin};
    } else {
        const auto coverage = band();
        const int first = static_cast<int>(std::floor(coverage.low / hzPerBin));
        const int last = static_cast<int>(std::ceil(coverage.high / hzPerBin));
        captureBins_ = {first, last - first + 1, hzPerBin};
    }
    updateWaterfallBins();
    for (int i = 0; i < fftSize_; ++i)
        window_[i] = static_cast<float>(0.5 - 0.5 * std::cos(6.283185307179586 * i / (fftSize_ - 1)));
}

void Receiver::setWaterfallRange(WaterfallRange range) {
    waterfallRange_ = range;
    updateWaterfallBins();
}

void Receiver::setWaterfallAutoLevel(bool enabled) {
    if (waterfallAutoLevel_ == enabled) return;
    waterfallAutoLevel_ = enabled;
    waterfallFloorDb_.reset();
}

void Receiver::updateWaterfallBins() {
    waterfallBins_ = captureBins_;
    if (!waterfallRange_ || !captureBins_.count) return;
    const auto [low, high] = *waterfallRange_;
    const int first = std::max(captureBins_.first, static_cast<int>(std::floor(low / captureBins_.hzPerBin)));
    const int end = std::min(captureBins_.first + captureBins_.count,
                             static_cast<int>(std::ceil(high / captureBins_.hzPerBin)) + 1);
    // Keep the neighboring bins needed to interpolate pixels at either edge.
    waterfallBins_.first = first;
    waterfallBins_.count = high > low ? std::max(0, end - first) : 0;
}

void Receiver::updateCaptureSpectrum(CaptureSpectrum info) {
    if (!info.sampleRate) return;
    if (info.sampleRate != sampleRate_) {
        configureDecoder({}, capacity_);
        configureSpectrum(info.sampleRate);
    }
    clearSpectrum();
}

void Receiver::start(int device, ReceiverMode mode, DecodeRange range, int capacity,
                     AudioSource source, const std::wstring& playbackId, int sampleRate,
                     std::unique_ptr<DesktopAudioCapture> stream) {
    if (running()) return;
    if (!(stream && mode == ReceiverMode::TciIq ? supportsTciIqCaptureRate(sampleRate)
                                                : supportsSampleRate(mode, sampleRate)))
        throw std::runtime_error("The selected sample rate is unavailable for this receiver mode.");
    mode_ = mode;
    const bool iq = !isAudioMode(mode);
    try {
        configureSpectrum(sampleRate);
        configureDecoder(range, capacity);
        const int count = iq ? 2 : 1;
        if (stream) {
            playback_ = std::move(stream);
        } else if (source == AudioSource::Desktop) {
            playback_ = openDesktopAudio(playbackId, sampleRate, count);
        } else if (source == AudioSource::Application) {
            playback_ = openApplicationAudio(playbackId, sampleRate, count);
        } else {
            initializeAudio();
            const auto index = device < 0 ? Pa_GetDefaultInputDevice() : device;
            const auto* info = Pa_GetDeviceInfo(index);
            if (!info || info->maxInputChannels < count)
                throw std::runtime_error(iq ? "Select a stereo input for SDR I/Q (IF)." : "No audio input is available.");
            PaStreamParameters capture{};
            capture.device = index;
            capture.channelCount = count;
            capture.sampleFormat = paInt16;
            capture.suggestedLatency = info->defaultLowInputLatency;
            const auto opened = Pa_OpenStream(&input_, &capture, nullptr, sampleRate, displayHop_, paNoFlag, nullptr, nullptr);
            if (opened == paInvalidSampleRate)
                throw std::runtime_error("The recording device does not support " + std::to_string(sampleRate) + " Hz.");
            requireAudio(opened);
            requireAudio(Pa_StartStream(input_));
        }
        spectrum_.fill(0);
        historyCount_ = 0;
        frames_.reserve(32);
    } catch (...) {
        stop();
        throw;
    }
}

void Receiver::stop() {
    playback_.reset();
    if (input_) {
        Pa_AbortStream(input_);
        Pa_CloseStream(input_);
        input_ = nullptr;
    }
    if (transform_) fftwf_destroy_plan(transform_);
    if (decoder_) md_delete(decoder_);
    transform_ = nullptr;
    decoder_ = nullptr;
    ++decoderGeneration_;
    fftInput_ = std::vector<float>{};
    fftOutput_ = std::vector<float>{};
    window_ = std::vector<float>{};
    sampleBlock_ = std::vector<std::int16_t>{};
    fftHistory_ = std::vector<std::int16_t>{};
    range_.reset();
    spectrum_.fill(0);
    inputLevel_ = {};
    historyCount_ = 0;
    frames_.clear();
    waterfallFrames_.clear();
}

bool Receiver::poll() {
    inputLevel_ = {};
    if (!running()) return false;
    const bool iq = !isAudioMode(mode_);
    const std::size_t channels = iq ? 2 : 1;
    frames_.clear();
    waterfallFrames_.clear();
    long blocks = 32;
    if (input_) {
        const auto available = Pa_GetStreamReadAvailable(input_);
        if (available < 0) requireAudio(static_cast<PaError>(available));
        blocks = std::min<long>(available / displayHop_, blocks);
    }
    auto* input = sampleBlock_.data();
    static constexpr int minSample = std::numeric_limits<std::int16_t>::min();
    static constexpr int maxSample = std::numeric_limits<std::int16_t>::max();
    const bool adjustGain = inputGain_ != 1.0f;
    const auto scale = [this](std::int16_t sample) {
        const float scaled = std::clamp(sample * inputGain_, static_cast<float>(minSample),
                                        static_cast<float>(maxSample));
        return static_cast<std::int16_t>(std::lround(scaled));
    };
    bool readSamples = false;
    for (long i = 0; i < blocks; ++i) {
        std::size_t count = displayHop_;
        if (playback_) {
            count = playback_->read(input, count);
            if (!count) break;
        } else {
            const auto result = Pa_ReadStream(input_, input, count);
            if (result != paInputOverflowed) requireAudio(result);
        }
        auto* end = input + count * channels;
        const auto [minimum, maximum] = std::minmax_element(input, end);
        const int low = adjustGain ? scale(*minimum) : *minimum;
        const int high = adjustGain ? scale(*maximum) : *maximum;
        inputLevel_.peak = std::max({inputLevel_.peak, -low, high});
        inputLevel_.clipped |= *minimum == minSample || *maximum == maxSample ||
                               low == minSample || high == maxSample;
        if (adjustGain) std::transform(input, end, input, scale);
        if (decoding_ && decoder_) {
            const int ok = iq ? md_process_iq_s16(decoder_, input, count)
                              : md_process_s16(decoder_, input, count);
            if (!ok) throw std::runtime_error("libmorsedec could not process the audio stream.");
        }
        analyze(input, count, channels);
        readSamples = true;
    }
    return readSamples;
}

void Receiver::analyze(const std::int16_t* samples, std::size_t count, std::size_t channels) {
    const auto fftLength = static_cast<std::size_t>(fftSize_);
    const auto coverage = band();
    const auto power = [&](int bin) {
        const auto* value = fftOutput_.data() + 2 * static_cast<std::size_t>(bin < 0 ? bin + fftSize_ : bin);
        return value[0] * value[0] + value[1] * value[1];
    };
    const float gain = (channels == 2 ? 2.0f : 4.0f) / fftSize_;
    const auto spectrumLevel = [gain](float power) {
        const float normalized = power * gain * gain;
        if (normalized <= 1e-9f) return 0.0f;
        const float db = 10 * std::log10(normalized);
        return std::clamp((db + 90) / 65, 0.0f, 1.0f);
    };
    const auto decibels = [gain](float power) {
        return 10.0f * std::log10(std::max(power * gain * gain, 1e-14f));
    };
    // Smooth over time so the color scale doesn't jump with individual CW marks.
    const float floorBlend = -std::expm1(-displayHop_ / (1.5f * sampleRate_));
    const auto waterfallLevel = [&](float power) {
        if (!waterfallFloorDb_) return spectrumLevel(power);
        // Keep strong carriers from saturating across several bins when the floor is low.
        const float span = -25.0f - *waterfallFloorDb_;
        return std::clamp((decibels(power) - *waterfallFloorDb_) / span, 0.0f, 1.0f);
    };
    const float firstBin = static_cast<float>(coverage.low) * fftSize_ / sampleRate_;
    const float binsPerRow = static_cast<float>(coverage.high - coverage.low) * fftSize_ /
                             (sampleRate_ * static_cast<float>(spectrum_.size() - 1));
    while (count) {
        const auto take = std::min(count, fftLength - historyCount_);
        std::copy_n(samples, take * channels, fftHistory_.data() + historyCount_ * channels);
        samples += take * channels;
        count -= take;
        historyCount_ += take;
        if (historyCount_ < fftLength) continue;
        for (std::size_t j = 0; j < fftLength * channels; ++j)
            fftInput_[j] = window_[j / channels] * fftHistory_[j] / 32768.0f;
        fftwf_execute(transform_);
        if (waterfallBins_.count) {
            if (waterfallAutoLevel_) {
                // Sample the capture band so panning or zooming does not change the reference level.
                std::array<float, 128> noise;
                const int bins = std::min(captureBins_.count, static_cast<int>(noise.size()));
                for (int i = 0; i < bins; ++i)
                    noise[i] = power(captureBins_.first + (2 * i + 1) * captureBins_.count / (2 * bins));
                auto median = noise.begin() + bins / 2;
                std::nth_element(noise.begin(), median, noise.begin() + bins);
                const float target = std::clamp(decibels(*median) + 6.0f, -130.0f, -45.0f);
                const auto previous = waterfallFloorDb_.value_or(target);
                waterfallFloorDb_ = previous + floorBlend * (target - previous);
            }
            const auto start = waterfallFrames_.size();
            waterfallFrames_.resize(start + waterfallBins_.count);
            auto* waterfall = waterfallFrames_.data() + start;
            for (int i = 0; i < waterfallBins_.count; ++i)
                waterfall[i] = static_cast<std::uint8_t>(waterfallLevel(power(waterfallBins_.first + i)) * 255 + 0.5f);
        }
        for (std::size_t j = 0; j < spectrum_.size(); ++j) {
            const float bin = firstBin + binsPerRow * static_cast<float>(j);
            float level = 0;
            if (binsPerRow > 1.0f) {
                // Keep narrow carriers visible when one display row represents several FFT bins.
                const auto first = static_cast<int>(std::ceil(j ? bin - binsPerRow / 2 : firstBin));
                const auto last = static_cast<int>(std::floor(j + 1 < spectrum_.size() ?
                                                             bin + binsPerRow / 2 : bin));
                for (int k = first; k <= last; ++k) level = std::max(level, power(k));
            } else {
                const auto lower = static_cast<int>(std::floor(bin));
                const float fraction = bin - lower;
                level = power(lower) * (1.0f - fraction) + power(lower + 1) * fraction;
            }
            spectrum_[j] = spectrumLevel(level);
        }
        frames_.push_back(spectrum_);
        historyCount_ = fftLength - displayHop_;
        std::memmove(fftHistory_.data(), fftHistory_.data() + displayHop_ * channels,
                     historyCount_ * channels * sizeof(*samples));
    }
}

std::vector<Channel> Receiver::channels() const {
    std::vector<Channel> result;
    if (!decoder_ || !decoding_) return result;
    const auto count = md_get_channel_count(decoder_);
    result.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        morsedec_channel state;
        if (!md_get_channel(decoder_, i, &state)) continue;
        if (range_ && (state.frequency < range_->first || state.frequency >= range_->second)) continue;
        Channel channel{};
        channel.id = state.id;
        channel.hz = static_cast<int>(std::lround(state.frequency));
        channel.wpm = static_cast<int>(std::lround(state.wpm));
        channel.state = state.state;
        if (std::isfinite(state.snr)) channel.snr = static_cast<int>(std::lround(state.snr));
        const morsedec_character* view = nullptr;
        std::size_t characters = 0;
        if (md_get_characters(decoder_, state.id, &view, &characters))
            decodeChannelText(channel, view, characters);
        result.push_back(std::move(channel));
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.hz < b.hz; });
    return result;
}
