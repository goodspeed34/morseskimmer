// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/receiver.h"

#include <array>
#include <iostream>
#include <stdexcept>

namespace {
class ToneCapture final : public DesktopAudioCapture {
public:
    explicit ToneCapture(std::int16_t amplitude) : amplitude_(amplitude) {}

    std::size_t read(std::int16_t* output, std::size_t frames) override {
        constexpr std::array<int, 4> i{1, 0, -1, 0}, q{0, 1, 0, -1};
        for (std::size_t n = 0; n < frames; ++n) {
            output[n * 2] = amplitude_ * i[phase_];
            output[n * 2 + 1] = amplitude_ * q[phase_];
            phase_ = (phase_ + 1) % i.size();
        }
        return frames;
    }

private:
    std::int16_t amplitude_;
    std::size_t phase_ = 0;
};

void require(bool condition, const char* error) {
    if (!condition) throw std::runtime_error(error);
}

std::uint8_t peak(const Receiver& receiver) {
    const auto& frames = receiver.waterfallFrames();
    require(!frames.empty(), "No waterfall data.");
    return *std::max_element(frames.begin(), frames.end());
}

void testAutoLevel() {
    Receiver quiet;
    quiet.start(-1, ReceiverMode::SdrIq, {}, decoderCapacity, AudioSource::Recording, {},
                defaultAudioSampleRate, std::make_unique<ToneCapture>(2));
    quiet.setWaterfallRange({11900, 12100});
    require(quiet.poll(), "Quiet capture failed.");
    const auto normalized = peak(quiet);
    const auto spectrum = quiet.spectrum();
    const auto generation = quiet.decoderGeneration();
    quiet.setWaterfallAutoLevel(false);
    require(quiet.poll(), "Fixed-scale capture failed.");
    require(normalized > 100 && peak(quiet) < 40, "Auto level did not reveal the quiet carrier.");
    require(quiet.spectrum() == spectrum && quiet.decoderGeneration() == generation,
            "Auto level changed the spectrum or reset the decoder.");

    Receiver silent;
    silent.start(-1, ReceiverMode::SdrIq, {}, decoderCapacity, AudioSource::Recording, {},
                 defaultAudioSampleRate, std::make_unique<ToneCapture>(0));
    require(silent.poll() && peak(silent) == 0, "Auto level brightened digital silence.");
}

void testCatchUp() {
    Receiver whole, sliced;
    for (auto* receiver : {&whole, &sliced})
        receiver->start(-1, ReceiverMode::SdrIq, {}, decoderCapacity, AudioSource::Recording, {},
                        defaultAudioSampleRate, std::make_unique<ToneCapture>(200));
    require(whole.poll(), "Whole capture failed.");
    std::vector<Receiver::Spectrum> spectra;
    std::vector<std::uint8_t> waterfall;
    // A zero budget yields after one block, including during FFT warmup.
    for (int i = 0; i < 32; ++i) {
        require(sliced.poll(std::chrono::milliseconds(0)), "A budgeted capture made no progress.");
        const auto& frames = sliced.spectrumFrames();
        spectra.insert(spectra.end(), frames.begin(), frames.end());
        const auto& pixels = sliced.waterfallFrames();
        waterfall.insert(waterfall.end(), pixels.begin(), pixels.end());
    }
    require(spectra == whole.spectrumFrames() && waterfall == whole.waterfallFrames(),
            "Yielding between blocks changed the spectrum or waterfall.");
}
}

int main() {
    try {
        testAutoLevel();
        testCatchUp();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
