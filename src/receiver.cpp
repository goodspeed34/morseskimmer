// SPDX-License-Identifier: GPL-3.0-or-later
#include "receiver.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

Receiver::~Receiver() { stop(); }

void Receiver::reset() {
    if (decoder_ && !md_reset(decoder_))
        throw std::runtime_error("LibMorse could not reset the decode session.");
    spectrum_.fill(0);
}

void Receiver::start(UINT device, ReceiverMode mode) {
    if (running()) return;
    mode_ = mode;
    const bool iq = mode == ReceiverMode::SoftRock;
    const auto band = receiverBand(mode);
    morsedec_config config;
    md_config_init(&config);
    config.sample_rate = sampleRate;
    config.min_frequency = static_cast<float>(band.low);
    config.max_frequency = static_cast<float>(band.high);
    config.max_channels = decoderCapacity;
    decoder_ = iq ? md_new_iq(&config) : md_new(&config);
    if (!decoder_) throw std::runtime_error("Could not initialize LibMorse.");
    try {
        transform_ = iq
            ? fftwf_plan_dft_1d(blockSize, reinterpret_cast<fftwf_complex*>(fftInput_.data()),
                               fftOutput_.data(), FFTW_FORWARD, FFTW_ESTIMATE)
            : fftwf_plan_dft_r2c_1d(blockSize, fftInput_.data(), fftOutput_.data(), FFTW_ESTIMATE);
        if (!transform_) throw std::runtime_error("Could not initialize the waterfall FFT.");
        for (int i = 0; i < blockSize; ++i)
            window_[i] = static_cast<float>(0.5 - 0.5 * std::cos(6.283185307179586 * i / (blockSize - 1)));
        const WORD channels = iq ? 2 : 1;
        const WORD alignment = channels * sizeof(std::int16_t);
        WAVEFORMATEX format{WAVE_FORMAT_PCM, channels, sampleRate, static_cast<DWORD>(sampleRate * alignment),
                            alignment, 16, 0};
        HWAVEIN input = nullptr;
        if (waveInOpen(&input, device, &format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
            throw std::runtime_error(iq ? "Could not open the SoftRock input at 48 kHz stereo."
                                        : "Could not open the radio input at 48 kHz mono.");
        input_ = input;
        next_ = 0;
        spectrum_.fill(0);
        for (auto& buffer : buffers_) {
            buffer.header = {};
            buffer.header.lpData = reinterpret_cast<char*>(buffer.samples.data());
            buffer.header.dwBufferLength = blockSize * alignment;
            if (waveInPrepareHeader(input_, &buffer.header, sizeof(WAVEHDR)) != MMSYSERR_NOERROR ||
                waveInAddBuffer(input_, &buffer.header, sizeof(WAVEHDR)) != MMSYSERR_NOERROR)
                throw std::runtime_error("Could not queue audio capture buffers.");
        }
        if (waveInStart(input_) != MMSYSERR_NOERROR)
            throw std::runtime_error("Could not start audio capture.");
    } catch (...) {
        stop();
        throw;
    }
}

void Receiver::stop() {
    if (input_) {
        waveInReset(input_);
        for (auto& buffer : buffers_) {
            if (buffer.header.dwFlags & WHDR_PREPARED)
                waveInUnprepareHeader(input_, &buffer.header, sizeof(WAVEHDR));
        }
        waveInClose(input_);
        input_ = nullptr;
    }
    if (transform_) fftwf_destroy_plan(transform_);
    if (decoder_) md_delete(decoder_);
    transform_ = nullptr;
    decoder_ = nullptr;
    spectrum_.fill(0);
}

bool Receiver::poll() {
    if (!input_) return false;
    const bool iq = mode_ == ReceiverMode::SoftRock;
    const std::size_t channels = iq ? 2 : 1;
    const auto band = receiverBand(mode_);
    bool updated = false;
    for (std::size_t i = 0; i < buffers_.size(); ++i) {
        auto& buffer = buffers_[next_];
        if (!(buffer.header.dwFlags & WHDR_DONE)) break;
        const auto count = buffer.header.dwBytesRecorded / (channels * sizeof(std::int16_t));
        if (count) {
            const int ok = iq ? md_process_iq_s16(decoder_, buffer.samples.data(), count)
                              : md_process_s16(decoder_, buffer.samples.data(), count);
            if (!ok) throw std::runtime_error("LibMorse could not process the audio stream.");
        }
        if (count == blockSize) {
            for (std::size_t j = 0; j < count * channels; ++j)
                fftInput_[j] = window_[j / channels] * buffer.samples[j] / 32768.0f;
            fftwf_execute(transform_);
            for (std::size_t j = 0; j < spectrum_.size(); ++j) {
                const float first = band.low + (band.high - band.low) * static_cast<float>(j) /
                                    spectrum_.size();
                const float last = first + static_cast<float>(band.high - band.low) / spectrum_.size();
                const int firstBin = static_cast<int>(std::ceil(first * blockSize / sampleRate));
                const int endBin = static_cast<int>(std::ceil(last * blockSize / sampleRate));
                float power = 0;
                for (int bin = firstBin; bin < std::max(firstBin + 1, endBin); ++bin) {
                    const auto& sample = fftOutput_[(bin + blockSize) % blockSize];
                    power = std::max(power, sample[0] * sample[0] + sample[1] * sample[1]);
                }
                const float magnitude = std::sqrt(power) * (iq ? 2 : 4) / blockSize;
                const float db = 20 * std::log10(std::max(magnitude, 1e-6f));
                spectrum_[j] = std::clamp((db + 90) / 65, 0.0f, 1.0f);
            }
            updated = true;
        }
        if (waveInAddBuffer(input_, &buffer.header, sizeof(WAVEHDR)) != MMSYSERR_NOERROR)
            throw std::runtime_error("Audio input stopped accepting buffers.");
        next_ = (next_ + 1) % buffers_.size();
    }
    return updated;
}

std::vector<Channel> Receiver::channels() const {
    std::vector<Channel> result;
    if (!decoder_) return result;
    const auto count = md_get_channel_count(decoder_);
    for (std::size_t i = 0; i < count; ++i) {
        morsedec_channel state;
        if (!md_get_channel(decoder_, i, &state)) continue;
        std::wstring text;
        std::size_t required = 0;
        if (md_get_text(decoder_, state.id, nullptr, 0, &required) && required) {
            std::vector<char> bytes(required);
            if (md_get_text(decoder_, state.id, bytes.data(), bytes.size(), &required))
                for (std::size_t j = 0; j + 1 < required; ++j)
                    text.push_back(static_cast<unsigned char>(bytes[j]));
        }
        std::wstring callsigns;
        const morsedec_character* view = nullptr;
        std::size_t characters = 0;
        if (md_get_characters(decoder_, state.id, &view, &characters)) {
            for (std::size_t j = 0; j < characters; ++j) {
                if (view[j].word_type != MORSEDEC_WORD_CALLSIGN) continue;
                callsigns.push_back(view[j].character);
                if (view[j].word_end) callsigns.push_back(L' ');
            }
        }
        result.push_back({state.id, static_cast<int>(std::lround(state.frequency)),
                          static_cast<int>(std::lround(state.wpm)),
                          std::move(text), std::move(callsigns)});
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.hz < b.hz; });
    return result;
}
