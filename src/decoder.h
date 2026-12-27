// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <morsedec.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

enum class DecoderEngine { Morsedec, Vail };

struct DecoderConfig {
    bool iq = false;
    int sampleRate = 48000;
    int low = 0, high = 0; // Requested passband in Hz: audio pitch, or signed offsets from the I/Q center.
    int capacity = 32;
};

// A multichannel CW decoder. Channels and characters use libmorsedec's records whichever engine made them.
// Calls on one decoder must be serialized.
class CwDecoder {
public:
    using Visitor = std::function<void(const morsedec_channel&, const morsedec_character*, std::size_t)>;
    virtual ~CwDecoder() = default;
    // Can the next block be submitted without waiting for background decoding?
    virtual bool readyFor(std::size_t) const { return true; }
    // Signed 16-bit audio, or interleaved I/Q pairs; frames counts samples or pairs.
    virtual void process(const std::int16_t* samples, std::size_t frames) = 0;
    virtual void reset() = 0;
    // I/Q only: move tracks by shiftHz (new offset minus old offset) and cover a new passband.
    virtual void retune(double shiftHz, int low, int high) = 0;
    // Keep a decoder on this frequency. Returns its channel ID, or 0 on failure.
    virtual std::uint64_t pin(int hz) = 0;
    virtual void unpin() = 0;
    virtual void visitChannels(const Visitor& visit) const = 0;
};

std::unique_ptr<CwDecoder> makeMorsedecDecoder(const DecoderConfig& config);
std::unique_ptr<CwDecoder> makeVailDecoder(const DecoderConfig& config);
