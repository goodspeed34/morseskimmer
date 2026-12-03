// SPDX-License-Identifier: GPL-3.0-or-later
#include "receiver.h"

#include <algorithm>
#include <cmath>
#include <cstring>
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
    if (decoder_ && !md_reset(decoder_))
        throw std::runtime_error("libmorsedec could not change decoding mode.");
    decoding_ = enabled;
}

void Receiver::reset() {
    resetDecoders();
    spectrum_.fill(0);
    historyCount_ = 0;
    frames_.clear();
}

void Receiver::resetDecoders() {
    if (decoder_ && !md_reset(decoder_))
        throw std::runtime_error("libmorsedec could not reset the decode session.");
}

bool Receiver::configureDecoder(DecodeRange range, int capacity) {
    if (range == range_ && capacity == capacity_) return false;
    morsedec_decoder_t* replacement = nullptr;
    if (range) {
        morsedec_config config;
        md_config_init(&config);
        config.sample_rate = sampleRate;
        // libmorsedec needs ten FFT bins on either side of a carrier for
        // tracking and noise measurement. Include those guard bins outside the
        // requested passband so signals at its edges can be detected.
        const float guard = 12.0f * sampleRate / 6144.0f;
        const float lowest = mode_ == ReceiverMode::SoftRock ? -sampleRate / 2.0f : 0.0f;
        config.min_frequency = std::max(lowest, range->first - guard);
        config.max_frequency = std::min(sampleRate / 2.0f, range->second + guard);
        config.max_channels = capacity;
        replacement = mode_ == ReceiverMode::SoftRock ? md_new_iq(&config) : md_new(&config);
        if (!replacement) throw std::runtime_error("Could not initialize libmorsedec for the selected decoder range.");
    }
    if (decoder_) md_delete(decoder_);
    decoder_ = replacement;
    range_ = range;
    capacity_ = capacity;
    return true;
}

void Receiver::start(int device, ReceiverMode mode, DecodeRange range, int capacity,
                     const std::optional<std::wstring>& playbackId) {
    if (running()) return;
    mode_ = mode;
    const bool iq = mode == ReceiverMode::SoftRock;
    try {
        configureDecoder(range, capacity);
        transform_ = iq
            ? fftwf_plan_dft_1d(fftSize, reinterpret_cast<fftwf_complex*>(fftInput_.data()),
                               fftOutput_.data(), FFTW_FORWARD, FFTW_ESTIMATE)
            : fftwf_plan_dft_r2c_1d(fftSize, fftInput_.data(), fftOutput_.data(), FFTW_ESTIMATE);
        if (!transform_) throw std::runtime_error("Could not initialize the waterfall FFT.");
        for (int i = 0; i < fftSize; ++i)
            window_[i] = static_cast<float>(0.5 - 0.5 * std::cos(6.283185307179586 * i / (fftSize - 1)));
        const int count = iq ? 2 : 1;
        if (playbackId) {
            playback_ = openDesktopAudio(*playbackId, sampleRate, count);
        } else {
            initializeAudio();
            const auto index = device < 0 ? Pa_GetDefaultInputDevice() : device;
            const auto* info = Pa_GetDeviceInfo(index);
            if (!info || info->maxInputChannels < count)
                throw std::runtime_error(iq ? "Select a stereo input for SoftRock." : "No audio input is available.");
            PaStreamParameters capture{};
            capture.device = index;
            capture.channelCount = count;
            capture.sampleFormat = paInt16;
            capture.suggestedLatency = info->defaultLowInputLatency;
            requireAudio(Pa_OpenStream(&input_, &capture, nullptr, sampleRate, displayHop, paNoFlag, nullptr, nullptr));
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
    range_.reset();
    spectrum_.fill(0);
    historyCount_ = 0;
    frames_.clear();
}

bool Receiver::poll() {
    if (!running()) return false;
    const bool iq = mode_ == ReceiverMode::SoftRock;
    const std::size_t channels = iq ? 2 : 1;
    frames_.clear();
    long blocks = 32;
    if (input_) {
        const auto available = Pa_GetStreamReadAvailable(input_);
        if (available < 0) requireAudio(static_cast<PaError>(available));
        blocks = std::min<long>(available / displayHop, blocks);
    }
    std::array<std::int16_t, displayHop * 2> input{};
    bool readSamples = false;
    for (long i = 0; i < blocks; ++i) {
        std::size_t count = displayHop;
        if (playback_) {
            count = playback_->read(input.data(), count);
            if (!count) break;
        } else {
            const auto result = Pa_ReadStream(input_, input.data(), count);
            if (result != paInputOverflowed) requireAudio(result);
        }
        if (decoding_ && decoder_) {
            const int ok = iq ? md_process_iq_s16(decoder_, input.data(), count)
                              : md_process_s16(decoder_, input.data(), count);
            if (!ok) throw std::runtime_error("libmorsedec could not process the audio stream.");
        }
        analyze(input.data(), count, channels);
        readSamples = true;
    }
    return readSamples;
}

void Receiver::analyze(const std::int16_t* samples, std::size_t count, std::size_t channels) {
    const auto band = receiverBand(mode_);
    const int first = band.low * fftSize / sampleRate;
    const int last = (band.high * fftSize + sampleRate - 1) / sampleRate;
    while (count) {
        const auto take = std::min(count, fftSize - historyCount_);
        std::copy_n(samples, take * channels, fftHistory_.data() + historyCount_ * channels);
        samples += take * channels;
        count -= take;
        historyCount_ += take;
        if (historyCount_ < fftSize) continue;
        for (std::size_t j = 0; j < fftSize * channels; ++j)
            fftInput_[j] = window_[j / channels] * fftHistory_[j] / 32768.0f;
        fftwf_execute(transform_);
        std::array<float, fftSize> power;
        for (int bin = first; bin <= last; ++bin) {
            const auto& value = fftOutput_[(bin + fftSize) % fftSize];
            power[bin - first] = value[0] * value[0] + value[1] * value[1];
        }
        for (std::size_t j = 0; j < spectrum_.size(); ++j) {
            const float bin = (band.low + (band.high - band.low) * static_cast<float>(j) /
                              (spectrum_.size() - 1)) * fftSize / sampleRate;
            const auto lower = static_cast<int>(std::floor(bin));
            const auto index = lower - first;
            const auto upper = std::min(lower + 1, last) - first;
            const float fraction = bin - lower;
            const float level = power[index] * (1.0f - fraction) + power[upper] * fraction;
            const float gain = (channels == 2 ? 2.0f : 4.0f) / fftSize;
            const float db = 10 * std::log10(std::max(level * gain * gain, 1e-12f));
            spectrum_[j] = std::clamp((db + 90) / 65, 0.0f, 1.0f);
        }
        frames_.push_back(spectrum_);
        historyCount_ = fftSize - displayHop;
        std::memmove(fftHistory_.data(), fftHistory_.data() + displayHop * channels,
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
