// SPDX-License-Identifier: GPL-3.0-or-later
#include "decoder.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace {
class MorsedecDecoder final : public CwDecoder {
public:
    explicit MorsedecDecoder(const DecoderConfig& settings) : iq_(settings.iq) {
        md_config_init(&config_);
        config_.sample_rate = settings.sampleRate;
        config_.fft_size = 2 * std::lround(settings.sampleRate * 0.064);
        config_.max_channels = settings.capacity;
        setRange(config_, settings.low, settings.high);
        decoder_.reset(iq_ ? md_new_iq(&config_) : md_new(&config_));
        if (!decoder_) throw std::runtime_error("Could not initialize libmorsedec for the selected decoder range.");
    }

    void process(const std::int16_t* samples, std::size_t frames) override {
        const int ok = iq_ ? md_process_iq_s16(decoder_.get(), samples, frames)
                           : md_process_s16(decoder_.get(), samples, frames);
        if (!ok) throw std::runtime_error("libmorsedec could not process the audio stream.");
    }

    void reset() override {
        if (!md_reset(decoder_.get())) throw std::runtime_error("libmorsedec could not reset the decode session.");
    }

    void retune(double shiftHz, int low, int high) override {
        auto next = config_;
        setRange(next, low, high);
        if (!md_retune_iq(decoder_.get(), shiftHz, next.min_frequency, next.max_frequency))
            throw std::runtime_error("Could not shift libmorsedec to the new I/Q center.");
        config_ = next;
    }

    std::uint64_t pin(int hz) override {
        if (!md_pin_frequency(decoder_.get(), static_cast<float>(hz))) return 0;
        const auto count = md_get_channel_count(decoder_.get());
        for (std::size_t i = 0; i < count; ++i) {
            morsedec_channel channel;
            if (md_get_channel(decoder_.get(), i, &channel) &&
                (channel.state == MORSEDEC_STATE_LOCKED_PAUSE || channel.state == MORSEDEC_STATE_LOCKED_DECODING))
                return channel.id;
        }
        return 0;
    }

    void unpin() override { md_unpin_frequency(decoder_.get()); }

    void visitChannels(const Visitor& visit) const override {
        const auto count = md_get_channel_count(decoder_.get());
        for (std::size_t i = 0; i < count; ++i) {
            morsedec_channel channel;
            if (!md_get_channel(decoder_.get(), i, &channel)) continue;
            const morsedec_character* characters = nullptr;
            std::size_t length = 0;
            if (!md_get_characters(decoder_.get(), channel.id, &characters, &length)) length = 0;
            visit(channel, characters, length);
        }
    }

private:
    struct Delete {
        void operator()(morsedec_decoder_t* decoder) const { md_delete(decoder); }
    };

    void setRange(morsedec_config& config, int low, int high) const {
        // libmorsedec needs ten FFT bins on either side of a carrier for
        // tracking and noise measurement. Include those guard bins outside the
        // requested passband so signals at its edges can be detected.
        const float rate = static_cast<float>(config.sample_rate);
        const float guard = 12.0f * rate / config.fft_size;
        config.min_frequency = std::max(iq_ ? -rate / 2.0f : 0.0f, low - guard);
        config.max_frequency = std::min(rate / 2.0f, high + guard);
    }

    bool iq_;
    morsedec_config config_;
    std::unique_ptr<morsedec_decoder_t, Delete> decoder_;
};
}

std::unique_ptr<CwDecoder> makeMorsedecDecoder(const DecoderConfig& config) {
    return std::make_unique<MorsedecDecoder>(config);
}
