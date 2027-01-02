// SPDX-License-Identifier: GPL-3.0-or-later
// With arguments, this receives from a real device: test-soapy-sdr --device ARGS HZ [RATE] [GAIN]
#include "../src/receiver.h"
#include "../src/soapy_sdr.h"

#ifdef MS_SOAPYSDR
#include <SoapySDR/Device.hpp>
#include <SoapySDR/Formats.hpp>
#include <SoapySDR/Registry.hpp>
#endif

#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace {
using namespace std::chrono_literals;
constexpr double pi = 3.14159265358979323846;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

// The level of one frequency, in dB of full scale.
template <typename Sample>
double level(const std::vector<Sample>& iq, double hz, double rate, double fullScale) {
    std::complex<double> sum;
    double weight = 0;
    const auto frames = iq.size() / 2;
    for (std::size_t i = 0; i < frames; ++i) {
        const double window = 0.42 - 0.5 * std::cos(2 * pi * i / frames) + 0.08 * std::cos(4 * pi * i / frames);
        sum += window * std::complex<double>(iq[2 * i], iq[2 * i + 1]) * std::polar(1.0, -2 * pi * hz / rate * i);
        weight += window;
    }
    return 20 * std::log10(std::abs(sum) / weight / fullScale + 1e-12);
}

void testRates() {
    const auto check = [](const std::vector<SoapySdrRateRange>& ranges, int wanted, double rate, int factor) {
        const auto chosen = chooseSoapySdrRate(ranges, wanted);
        require(std::abs(chosen.hardwareRate - rate) < 1 && chosen.decimation == factor,
                "Wrong device rate for " + std::to_string(wanted) + " Hz: " + std::to_string(chosen.hardwareRate) +
                " / " + std::to_string(chosen.decimation));
    };
    std::vector<SoapySdrRateRange> sdrplay{{2e6, 10.66e6}};
    for (const double rate : {62500., 96000., 125000., 192000., 250000., 384000., 500000., 768000., 1e6})
        sdrplay.push_back({rate, rate});
    check(sdrplay, 48000, 192000, 4);
    check(sdrplay, 96000, 384000, 4);
    check(sdrplay, 192000, 768000, 4);
    check(sdrplay, 384000, 2304000, 6);
    const std::vector<SoapySdrRateRange> rtl{{225001, 300000}, {900001, 3200000}};
    check({{370000, 410000, 20000}}, 96000, 390000, 4);
    check({{380000, 410000, 20000}}, 96000, 380000, 4);
    check(rtl, 96000, 960000, 10);
    check(rtl, 192000, 960000, 5);
    check({{2.5e6, 2.5e6}, {10e6, 10e6}}, 96000, 2.5e6, 26);
    // Without room to tune off center, a rate that needs no filter is best.
    check({{384000, 384000}, {768000, 768000}}, 384000, 384000, 1);
    check({{768000, 768000}}, 384000, 768000, 2);
    require(!chooseSoapySdrRate({}, 96000).decimation, "Chose a rate from an empty list.");
}

void testDecimator() {
    constexpr double rate = 384000;
    for (const int quarter : {-1, 0, 1}) {
        const double center = quarter * rate / 4;
        const auto response = [&](double offset, double at) {
            IqDecimator decimator(4, quarter);
            std::vector<float> input, output;
            for (int i = 0; i < 40000; ++i) {
                const double phase = 2 * pi * std::fmod((center + offset) / rate * i, 1.0);
                input.push_back(static_cast<float>(std::cos(phase)));
                input.push_back(static_cast<float>(std::sin(phase)));
            }
            // Uneven pieces must give the same result as one block.
            for (std::size_t at = 0, size = 1; at < 40000; at += size, size = size % 977 + 31) {
                size = std::min<std::size_t>(size, 40000 - at);
                decimator.process(input.data() + 2 * at, size, output);
            }
            return level(output, at, rate / 4, 1.0);
        };
        require(std::abs(response(12000, 12000)) < 0.1 && std::abs(response(-40000, -40000)) < 0.1,
                "The decimator changes signals in its passband.");
        require(response(12000, -12000) < -80, "The decimator mirrors signals.");
        for (const double outside : {50000., 60000., 96000., 130000., -52000.})
            require(response(outside, outside > 0 ? std::remainder(outside, 96000) : outside + 96000) < -75,
                    "A signal outside the band folds into view.");
    }
}

void testWideDecimation() {
    // Frequencies are in units of the final sample rate. Include aliases
    // around both the intermediate and final sampling frequencies.
    for (const auto [factor, intermediate] : {std::pair{8, 2}, {9, 3}, {26, 2}, {104, 4}, {208, 4}, {17, 1}}) {
        for (const int quarter : {-1, 1}) {
            IqDecimator decimator(factor, quarter);
            std::vector<float> input, whole, sliced;
            const int frames = 1400 * factor + 11;
            for (int i = 0; i < frames; ++i) {
                const auto tone = [&](double hz) {
                    return std::polar(1.0, 2 * pi * (quarter * 0.25 + hz / factor) * i);
                };
                const auto sample = tone(0.125) + tone(-0.44) + tone(0.55) + tone(intermediate - 0.4)
                                  + tone(-intermediate + 0.25);
                input.push_back(static_cast<float>(sample.real()));
                input.push_back(static_cast<float>(sample.imag()));
            }
            decimator.process(input.data(), frames, whole);
            require(whole.size() > 2400, "Insufficient output from wide I/Q decimation.");
            for (double hz : {0.125, -0.44})
                require(std::abs(level(whole, hz, 1, 1)) < 0.1, "Wide I/Q decimation lost a passband signal.");
            for (double hz : {-0.45, -0.4, 0.25})
                require(level(whole, hz, 1, 1) < -75, "A decimation stage aliased a signal into the passband.");

            decimator.reset();
            for (int at = 0; at < frames;) {
                const int count = std::min(frames - at, 1 + at % 997);
                decimator.process(input.data() + 2 * at, count, sliced);
                at += count;
            }
            require(sliced == whole, "Reset or a partial I/Q block changed the decimated signal.");
        }
    }
}

#ifdef MS_SOAPYSDR
constexpr double stationHz = 14032000, strongHz = 14150000;
std::atomic<int> openDevices{0}, openStreams{0};
std::atomic<bool> failActivation{false};

// Has a DC spike and a mirror image, as zero-IF receivers do.
class FakeDevice final : public SoapySDR::Device {
public:
    FakeDevice() { ++openDevices; }
    ~FakeDevice() override { --openDevices; }
    size_t getNumChannels(const int) const override { return 1; }
    std::vector<std::string> listAntennas(const int, const size_t) const override { return {"A", "B"}; }
    std::vector<std::string> listGains(const int, const size_t) const override { return {"IFGR", "RFGR"}; }
    bool hasGainMode(const int, const size_t) const override { return true; }
    void setGainMode(const int, const size_t, const bool) override {}
    void setGain(const int, const size_t, const std::string&, const double) override {}
    SoapySDR::RangeList getSampleRateRange(const int, const size_t) const override { return {{384000, 384000}, {2e6, 1e7}}; }
    void setSampleRate(const int, const size_t, const double rate) override { rate_ = rate; }
    double getSampleRate(const int, const size_t) const override { return rate_; }
    SoapySDR::RangeList getFrequencyRange(const int, const size_t) const override { return {{1000, 2e9}}; }
    void setFrequency(const int, const size_t, const double hz, const SoapySDR::Kwargs&) override { hz_ = hz; }
    double getFrequency(const int, const size_t) const override { return hz_; }
    SoapySDR::Stream* setupStream(const int, const std::string& format, const std::vector<size_t>&,
                                  const SoapySDR::Kwargs&) override {
        require(format == SOAPY_SDR_CF32, "Unexpected stream format.");
        ++openStreams;
        return reinterpret_cast<SoapySDR::Stream*>(this);
    }
    void closeStream(SoapySDR::Stream*) override { --openStreams; }
    size_t getStreamMTU(SoapySDR::Stream*) const override { return 4096; }
    int activateStream(SoapySDR::Stream*, const int, const long long, const size_t) override {
        if (failActivation) throw std::runtime_error("Activation failed");
        return 0;
    }
    int deactivateStream(SoapySDR::Stream*, const int, const long long) override {
        if (failActivation) throw std::runtime_error("Deactivation failed");
        return 0;
    }
    int readStream(SoapySDR::Stream*, void* const* buffers, const size_t count, int&, long long&, const long) override {
        auto* out = static_cast<std::complex<float>*>(buffers[0]);
        for (size_t i = 0; i < count; ++i, ++sample_) {
            std::complex<double> value = 0.2;
            for (const double hz : {stationHz, strongHz}) {
                const double offset = hz - hz_;
                if (std::abs(offset) >= rate_ / 2) continue;
                const auto tone = std::polar(0.1, 2 * pi * std::fmod(offset / rate_ * static_cast<double>(sample_), 1.0));
                value += tone + 0.03 * std::conj(tone);
            }
            out[i] = std::complex<float>(value);
        }
        std::this_thread::sleep_for(2ms);
        return static_cast<int>(count);
    }

private:
    double rate_ = 0, hz_ = 0;
    long long sample_ = 0;
};

const SoapySDR::Registry fake("morseskimmer-fake",
    [](const SoapySDR::Kwargs&) { return SoapySDR::KwargsList{{{"serial", "1"}, {"label", "Fake, one"}}}; },
    [](const SoapySDR::Kwargs&) -> SoapySDR::Device* { return new FakeDevice; }, SOAPY_SDR_ABI_VERSION);

template <typename Predicate>
void waitFor(TunableCapture& capture, Predicate condition) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    do {
        capture.service();
        if (condition()) return;
        std::this_thread::sleep_for(2ms);
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("Timed out waiting for the SDR.");
}

std::vector<std::int16_t> receive(TunableCapture& capture, std::size_t frames) {
    std::vector<std::int16_t> samples;
    std::vector<std::int16_t> block(2048);
    waitFor(capture, [&] {
        const auto count = capture.read(block.data(), 1024);
        samples.insert(samples.end(), block.begin(), block.begin() + static_cast<std::ptrdiff_t>(2 * count));
        return samples.size() >= frames * 2;
    });
    return samples;
}

SoapySdrSettings fakeSettings() {
    SoapySdrSettings settings;
    settings.device = "driver=morseskimmer-fake";
    settings.centerHz = 14020000;
    return settings;
}

void testCapture() {
    const auto capture = openSoapySdr(fakeSettings());
    waitFor(*capture, [&] { return capture->ready(); });
    std::int16_t early[2];
    require(!capture->read(early, 1), "Samples arrived before their center frequency.");
    require(!(capture->spectrumInfo() != CaptureSpectrum{14020000, 96000}), "Wrong SDR stream metadata.");
    auto samples = receive(*capture, 9600);
    require(std::abs(level(samples, 12000, 96000, 32768) + 20) < 0.5, "The station is missing or has the wrong level.");
    require(level(samples, 0, 96000, 32768) < -75, "The DC spike is in view.");
    require(level(samples, -12000, 96000, 32768) < -75, "The mirror image is in view.");
    require(level(samples, 34000, 96000, 32768) < -75, "An outside signal folded into view.");

    require(capture->canTune(7030000) && !capture->canTune(3000000000) && !capture->canTune(0), "Wrong tuning range.");
    capture->requestFrequency(14040000);
    waitFor(*capture, [&] { return capture->spectrumInfo().centerHz == 14040000; });
    samples = receive(*capture, 9600);
    require(std::abs(level(samples, -8000, 96000, 32768) + 20) < 0.5, "The station is missing after tuning.");
    require(level(samples, 12000, 96000, 32768) < -75, "Old samples remained after tuning.");
    // Near the bottom of the range, only the other side is left to tune to.
    capture->requestFrequency(60000);
    waitFor(*capture, [&] { return capture->spectrumInfo().centerHz == 60000; });
}

void testCorrection() {
    auto settings = fakeSettings();
    settings.ppm = 10;
    const auto capture = openSoapySdr(settings);
    waitFor(*capture, [&] { return capture->ready(); });
    require(capture->spectrumInfo().centerHz == 14020000, "Correction changed the reported center.");
    // The fake device's oscillator is exact, so correcting it by 10 ppm moves the station by its offset.
    const auto samples = receive(*capture, 9600);
    require(std::abs(level(samples, 12000 + 139, 96000, 32768) + 20) < 1, "Correction has the wrong size or sign.");
}

void testErrors() {
    const auto rejects = [](const SoapySdrSettings& settings, const std::string& text) {
        std::string message;
        try {
            const auto capture = openSoapySdr(settings);
            waitFor(*capture, [&] { return capture->ready(); });
        } catch (const std::exception& error) {
            message = error.what();
        }
        require(message.find(text) != std::string::npos, "Expected an error with \"" + text + "\", got: " + message);
    };
    auto settings = fakeSettings();
    failActivation = true;
    rejects(settings, "Activation failed");
    failActivation = false;
    require(!openStreams, "Activation failure leaked a stream.");
    settings.antenna = "C";
    rejects(settings, "Available: A, B");
    settings = fakeSettings();
    settings.gain = "30";
    rejects(settings, "IFGR=40");
    settings.gain = "LNA=3";
    rejects(settings, "Available: IFGR, RFGR");
    settings.gain = "IFGR=x";
    rejects(settings, "gain in dB");
    settings = fakeSettings();
    settings.centerHz = 5000000000;
    rejects(settings, "tuning range");
    settings = fakeSettings();
    settings.gain = "IFGR=40, RFGR=4";
    settings.antenna = "B";
    const auto capture = openSoapySdr(settings);
    waitFor(*capture, [&] { return capture->ready(); });
}

void testDevices() {
    bool found = false;
    for (const auto& device : soapySdrDevices())
        found |= device.label == "Fake, one" && device.arguments.find("driver=morseskimmer-fake") != std::string::npos &&
                 device.arguments.find("label") == std::string::npos;
    require(found, "The device list is missing a device.");
}

void receiveDevice(int argc, char** argv) {
    SoapySdrSettings settings;
    settings.device = argv[2];
    settings.centerHz = std::stoll(argv[3]);
    if (argc > 4) settings.sampleRate = std::stoi(argv[4]);
    if (argc > 5) settings.gain = argv[5];
    auto capture = openSoapySdr(settings);
    const auto start = std::chrono::steady_clock::now();
    while (!capture->ready()) {
        capture->service();
        std::this_thread::sleep_for(5ms);
    }
    const auto seconds = [](auto since) {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
    };
    const auto info = capture->spectrumInfo();
    std::cout << "ready after " << seconds(start) << " s, center " << info.centerHz << " Hz, rate " << info.sampleRate << '\n';
    auto* stream = capture.get();
    Receiver receiver;
    receiver.start(-1, ReceiverMode::SoapySdr, std::pair{-info.sampleRate / 2, info.sampleRate / 2}, 64,
                   AudioSource::Recording, {}, info.sampleRate, std::move(capture));
    const auto listen = [&](double duration) {
        std::vector<double> mean(Receiver::Spectrum{}.size());
        std::size_t frames = 0;
        int peak = 0;
        bool clipped = false;
        const auto since = std::chrono::steady_clock::now();
        while (seconds(since) < duration) {
            stream->service();
            stream->spectrumInfo();
            if (receiver.poll()) {
                peak = std::max(peak, receiver.inputLevel().peak);
                clipped |= receiver.inputLevel().clipped;
                for (const auto& frame : receiver.spectrumFrames()) {
                    for (std::size_t i = 0; i < mean.size(); ++i) mean[i] += frame[i];
                    ++frames;
                }
            }
            std::this_thread::sleep_for(5ms);
        }
        std::cout << "frames/s " << frames / seconds(since) << ", peak " << peak << (clipped ? " CLIPPED" : "") << "\nlevels";
        for (std::size_t i = 0; i < mean.size(); i += 32) {
            double sum = 0;
            for (std::size_t j = i; j < i + 32; ++j) sum += mean[j];
            std::cout << ' ' << std::lround(sum / 32 / frames * 65 - 90);
        }
        std::cout << " dB, center " << std::lround(mean[256] / frames * 65 - 90) << '\n';
        for (const auto& channel : receiver.channels())
            std::wcout << stream->spectrumInfo().centerHz + channel.hz << L" Hz " << channel.wpm << L" WPM "
                       << channel.snr.value_or(-99) << L" dB  " << channel.text << L"\n";
        std::wcout.flush();
    };
    listen(25);
    const auto next = settings.centerHz + info.sampleRate / 4;
    stream->requestFrequency(next);
    const auto tuning = std::chrono::steady_clock::now();
    while (stream->spectrumInfo().centerHz != next && seconds(tuning) < 3) std::this_thread::sleep_for(1ms);
    std::cout << "retuned to " << stream->spectrumInfo().centerHz << " in " << seconds(tuning) << " s\n";
    receiver.resetDecoders();
    listen(8);
}
#endif
}

int main(int argc, char** argv) {
    try {
#ifdef MS_SOAPYSDR
        if (argc > 3 && std::string(argv[1]) == "--device") {
            receiveDevice(argc, argv);
            return 0;
        }
#else
        (void)argc;
        (void)argv;
#endif
        testRates();
        testDecimator();
        testWideDecimation();
#ifdef MS_SOAPYSDR
        testCapture();
        testCorrection();
        testErrors();
        testDevices();
        require(!openDevices, "A device was left open.");
#endif
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
