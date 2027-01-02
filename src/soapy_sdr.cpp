// SPDX-License-Identifier: GPL-3.0-or-later
#include "soapy_sdr.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#ifdef MS_SOAPYSDR
#include <SoapySDR/Device.hpp>
#include <SoapySDR/Errors.hpp>
#include <SoapySDR/Formats.hpp>

#include <atomic>
#include <chrono>
#include <deque>
#include <exception>
#include <mutex>
#include <thread>
#endif

namespace {
constexpr double pi = 3.14159265358979323846;
// Decimating by this much leaves room to tune the device a quarter of its rate away.
constexpr int offsetDecimation = 4;

double besselI0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 64 && term > sum * 1e-12; ++k) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
    }
    return sum;
}

// Independent lanes let the compiler vectorize without relaxed floating point.
float dot(const float* a, const float* b, std::size_t count) {
    constexpr std::size_t lanes = 16;
    std::array<float, lanes> sums{};
    std::size_t i = 0;
    for (; i + lanes <= count; i += lanes)
        for (std::size_t j = 0; j < lanes; ++j) sums[j] += a[i + j] * b[i + j];
    float total = 0;
    for (; i < count; ++i) total += a[i] * b[i];
    for (const float sum : sums) total += sum;
    return total;
}
}

SoapySdrRate chooseSoapySdrRate(const std::vector<SoapySdrRateRange>& ranges, int wanted) {
    SoapySdrRate best;
    double bestCost = 0;
    for (const auto& range : ranges) {
        const double low = range.low, high = range.high, step = range.step;
        if (!(high > 0) || high < low) continue;
        for (int factor = 1; factor <= 512; ++factor) {
            const double target = std::clamp(static_cast<double>(wanted) * factor, low, high);
            // Check both neighbors since one can fall outside the decoder's limits.
            const auto consider = [&](double rate) {
                if (rate < low || rate > high) return;
                const double output = rate / factor;
                if (output < minSoapySdrSampleRate || output > maxSoapySdrSampleRate) return;
                // Come close to the wanted rate, avoid a DC spike in view, then prefer the least work.
                const double cost = 2 * std::abs(std::log(output / wanted)) + (factor < offsetDecimation ? 1 : 0) + rate * 1e-9;
                if (!best.decimation || cost < bestCost) {
                    best = {rate, factor};
                    bestCost = cost;
                }
            };
            if (step > 0) {
                const double below = low + std::floor((target - low) / step) * step;
                consider(below);
                consider(below + step);
            } else {
                consider(target);
            }
        }
    }
    return best;
}

namespace {
// Pass and stop frequencies are fractions of this stage's output rate.
std::vector<float> lowPass(int factor, double pass, double stop, double attenuation) {
    const double beta = 0.1102 * (attenuation - 8.7);
    const int length = static_cast<int>(std::ceil((attenuation - 8) * factor / (2.285 * 2 * pi * (stop - pass)))) | 1;
    const double cutoff = (pass + stop) / 2 / factor;
    std::vector<double> taps(length);
    double sum = 0;
    for (int i = 0; i < length; ++i) {
        const double t = i - (length - 1) / 2;
        const double sinc = t == 0 ? 2 * cutoff : std::sin(2 * pi * cutoff * t) / (pi * t);
        const double x = 2.0 * i / (length - 1) - 1;
        taps[i] = sinc * besselI0(beta * std::sqrt(std::max(0.0, 1 - x * x)));
        sum += taps[i];
    }
    std::vector<float> result;
    result.reserve(length);
    for (const double tap : taps) result.push_back(static_cast<float>(tap / sum));
    return result;
}
}

IqDecimator::IqDecimator(int factor, int quarter) : quarter_(quarter) {
    if (factor < 1) throw std::invalid_argument("Invalid I/Q decimation factor.");
    // Leave a small divisor for the steep final filter. Prime factors and
    // small reductions use the original single-stage response.
    if (factor >= 8) {
        int last = 0;
        for (int divisor = 2; divisor * divisor <= factor; ++divisor) {
            if (factor % divisor) continue;
            last = divisor;
            if (last >= 4) break;
        }
        if (last) {
            first_.factor = factor / last;
            // Only the final Nyquist band must survive. Its nearest alias
            // starts at one intermediate sample rate minus that bandwidth.
            const double edge = 0.5 / last;
            first_.taps = lowPass(first_.factor, edge, 1 - edge, 100);
            factor = last;
        }
    }
    final_.factor = factor;
    final_.taps = factor == 1 ? std::vector<float>{1} : lowPass(factor, 0.44, 0.5, 80);
}

void IqDecimator::reset() {
    phase_ = 0;
    for (auto* stage : {&first_, &final_}) {
        stage->re.clear();
        stage->im.clear();
    }
}

void IqDecimator::process(const float* iq, std::size_t frames, std::vector<float>& out) {
    auto& input = first_.factor > 1 ? first_ : final_;
    for (std::size_t i = 0; i < frames; ++i) {
        const float re = iq[2 * i], im = iq[2 * i + 1];
        // Turn back by a quarter each sample, which moves the wanted center to zero.
        switch (phase_) {
            case 0: input.re.push_back(re); input.im.push_back(im); break;
            case 1: input.re.push_back(im); input.im.push_back(-re); break;
            case 2: input.re.push_back(-re); input.im.push_back(-im); break;
            default: input.re.push_back(-im); input.im.push_back(re); break;
        }
        phase_ = (phase_ + static_cast<unsigned>(quarter_ + 4)) % 4;
    }
    // Each kernel spans at least one stride. Keep the incomplete window
    // for the next call, even when a device splits a block mid-stride.
    const auto filter = [](Stage& stage, auto emit) {
        const auto length = stage.taps.size();
        std::size_t used = 0;
        for (; used + length <= stage.re.size(); used += stage.factor) {
            emit(dot(stage.re.data() + used, stage.taps.data(), length),
                 dot(stage.im.data() + used, stage.taps.data(), length));
        }
        if (used) {
            stage.re.erase(stage.re.begin(), stage.re.begin() + used);
            stage.im.erase(stage.im.begin(), stage.im.begin() + used);
        }
    };
    if (first_.factor > 1) {
        filter(first_, [this](float re, float im) {
            final_.re.push_back(re);
            final_.im.push_back(im);
        });
    }
    filter(final_, [&](float re, float im) {
        out.push_back(re);
        out.push_back(im);
    });
}

#ifdef MS_SOAPYSDR
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::size_t channel = 0;
constexpr long readTimeoutUs = 100000;
constexpr auto dataTimeout = 8s;
constexpr double settleSeconds = 0.05; // Samples to drop after tuning.

std::string joined(const std::vector<std::string>& names) {
    std::string result;
    for (const auto& name : names) result += (result.empty() ? "" : ", ") + name;
    return result;
}

double number(const std::string& text, const char* message) {
    std::size_t end = 0;
    double value = 0;
    try {
        value = std::stod(text, &end);
    } catch (const std::exception&) {
        throw std::runtime_error(message);
    }
    if (text.find_first_not_of(" \t", end) != std::string::npos || !std::isfinite(value))
        throw std::runtime_error(message);
    return value;
}

struct CloseDevice {
    void operator()(SoapySDR::Device* device) const {
        try {
            SoapySDR::Device::unmake(device);
        } catch (const std::exception&) {
            // Nothing more can be done for a device that fails to close.
        }
    }
};

struct OpenStream {
    explicit OpenStream(SoapySDR::Device& owner)
        : device(owner), stream(owner.setupStream(SOAPY_SDR_RX, SOAPY_SDR_CF32, {channel})) {
        if (!stream) throw std::runtime_error("Could not open the SDR's I/Q stream.");
        try {
            const int result = device.activateStream(stream);
            if (result) throw std::runtime_error(std::string("Could not start the SDR: ") + SoapySDR::errToStr(result));
        } catch (...) {
            close();
            throw;
        }
    }
    ~OpenStream() { close(); }
    OpenStream(const OpenStream&) = delete;
    OpenStream& operator=(const OpenStream&) = delete;

    void close() noexcept {
        try {
            device.deactivateStream(stream);
        } catch (...) {
            // Still release the stream if deactivation failed.
        }
        try {
            device.closeStream(stream);
        } catch (...) {
            // The device is closed next.
        }
    }

    SoapySDR::Device& device;
    SoapySDR::Stream* stream;
};

class SoapySdrCapture final : public TunableCapture {
public:
    explicit SoapySdrCapture(const SoapySdrSettings& settings) : settings_(settings), target_(settings.centerHz) {
        thread_ = std::thread([this] {
            try {
                run();
            } catch (...) {
                const std::lock_guard<std::mutex> lock(mutex_);
                error_ = std::current_exception();
            }
        });
    }

    ~SoapySdrCapture() override {
        quit_ = true;
        thread_.join();
    }

    void service() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (error_) std::rethrow_exception(error_);
    }

    bool ready() const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        return ready_;
    }

    bool canTune(std::int64_t hz) const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        return hz > 0 && quarterFor(static_cast<double>(hz)).second;
    }

    void requestFrequency(std::int64_t hz) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (hz <= 0 || !quarterFor(static_cast<double>(hz)).second)
            throw std::runtime_error("The frequency is outside the SDR's tuning range.");
        target_ = hz;
    }

    CaptureSpectrum spectrumInfo() override {
        const std::lock_guard<std::mutex> lock(mutex_);
        reportedCenter_ = info_.centerHz;
        return info_;
    }

    std::size_t read(std::int16_t* output, std::size_t frames) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        // The caller must learn of a new center before it gets samples from there.
        if (reportedCenter_ != info_.centerHz) return 0;
        frames = std::min(frames, samples_.size() / 2);
        const auto end = samples_.begin() + static_cast<std::ptrdiff_t>(frames * 2);
        std::copy(samples_.begin(), end, output);
        samples_.erase(samples_.begin(), end);
        return frames;
    }

private:
    double scale() const { return 1 + settings_.ppm * 1e-6; }

    bool deviceTunes(double hz) const {
        return std::any_of(tuning_.begin(), tuning_.end(), [&](const auto& range) {
            return hz / scale() >= range.minimum() && hz / scale() <= range.maximum();
        });
    }

    // Which side of the device's center the wanted one goes on, and whether the device can tune there.
    std::pair<int, bool> quarterFor(double hz) const {
        if (decimation_ < offsetDecimation) return {0, deviceTunes(hz)};
        if (deviceTunes(hz - hardwareRate_ / 4)) return {1, true};
        return {-1, deviceTunes(hz + hardwareRate_ / 4)};
    }

    void configure(SoapySDR::Device& device) {
        if (!device.getNumChannels(SOAPY_SDR_RX)) throw std::runtime_error("The SDR has no receive channel.");
        if (!settings_.antenna.empty()) {
            const auto antennas = device.listAntennas(SOAPY_SDR_RX, channel);
            if (std::find(antennas.begin(), antennas.end(), settings_.antenna) == antennas.end())
                throw std::runtime_error("The SDR has no antenna named " + settings_.antenna +
                                         ". Available: " + joined(antennas));
            device.setAntenna(SOAPY_SDR_RX, channel, settings_.antenna);
        }
        std::vector<SoapySdrRateRange> rates;
        for (const auto& range : device.getSampleRateRange(SOAPY_SDR_RX, channel))
            rates.push_back({range.minimum(), range.maximum(), range.step()});
        const auto rate = chooseSoapySdrRate(rates, settings_.sampleRate);
        if (!rate.decimation) throw std::runtime_error("The SDR offers no usable sample rate.");
        device.setSampleRate(SOAPY_SDR_RX, channel, rate.hardwareRate);
        const double actual = device.getSampleRate(SOAPY_SDR_RX, channel);
        if (!std::isfinite(actual) || std::abs(actual / rate.hardwareRate - 1) > 0.01)
            throw std::runtime_error("The SDR did not accept its sample rate.");
        for (const auto& [key, value] : SoapySDR::KwargsFromString(settings_.options)) device.writeSetting(key, value);
        setGain(device);
        const std::lock_guard<std::mutex> lock(mutex_);
        hardwareRate_ = actual;
        decimation_ = rate.decimation;
        info_.sampleRate = static_cast<int>(std::lround(actual / rate.decimation));
        tuning_ = device.getFrequencyRange(SOAPY_SDR_RX, channel);
    }

    void setGain(SoapySDR::Device& device) const {
        const bool hasAutomatic = device.hasGainMode(SOAPY_SDR_RX, channel);
        const bool automatic = settings_.gain.find_first_not_of(" \t") == std::string::npos;
        if (hasAutomatic) device.setGainMode(SOAPY_SDR_RX, channel, automatic);
        if (automatic) return;
        constexpr auto message = "Enter the SDR gain in dB, or by element such as LNA=16, VGA=20.";
        const auto elements = device.listGains(SOAPY_SDR_RX, channel);
        if (settings_.gain.find('=') == std::string::npos) {
            // SDRplay's elements are gain reductions, so SoapySDR's overall gain would work backwards.
            if (std::find(elements.begin(), elements.end(), "IFGR") != elements.end())
                throw std::runtime_error("Set the SDRplay gain reductions by element, such as IFGR=40, RFGR=4.");
            device.setGain(SOAPY_SDR_RX, channel, number(settings_.gain, message));
            return;
        }
        for (const auto& [name, value] : SoapySDR::KwargsFromString(settings_.gain)) {
            if (std::find(elements.begin(), elements.end(), name) == elements.end())
                throw std::runtime_error("The SDR has no gain element named " + name +
                                         ". Available: " + joined(elements));
            device.setGain(SOAPY_SDR_RX, channel, name, number(value, message));
        }
    }

    // Returns the side the wanted center is on.
    int tune(SoapySDR::Device& device, std::int64_t hz) {
        int quarter;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            const auto [side, possible] = quarterFor(static_cast<double>(hz));
            if (!possible) throw std::runtime_error("The frequency is outside the SDR's tuning range.");
            quarter = side;
        }
        const double offset = quarter * hardwareRate_ / 4;
        device.setFrequency(SOAPY_SDR_RX, channel, (static_cast<double>(hz) - offset) / scale());
        const double center = device.getFrequency(SOAPY_SDR_RX, channel) * scale() + offset;
        const std::lock_guard<std::mutex> lock(mutex_);
        samples_.clear();
        info_.centerHz = std::llround(center);
        return quarter;
    }

    void run() {
        const std::unique_ptr<SoapySDR::Device, CloseDevice> device(SoapySDR::Device::make(settings_.device));
        if (!device) throw std::runtime_error("Could not open the SDR.");
        configure(*device);
        std::int64_t tuned = settings_.centerHz;
        IqDecimator decimator(decimation_, tune(*device, tuned));
        const OpenStream stream(*device);
        const auto chunk = std::clamp<std::size_t>(device->getStreamMTU(stream.stream), 1024, 65536);
        const auto settle = static_cast<std::size_t>(hardwareRate_ * settleSeconds);
        const auto limit = static_cast<std::size_t>(info_.sampleRate) * 4; // Two seconds.
        std::vector<float> input(chunk * 2), output;
        std::size_t skip = settle;
        auto deadline = Clock::now() + dataTimeout;
        while (!quit_) {
            std::int64_t target;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                target = target_;
            }
            if (target != tuned) {
                tuned = target;
                decimator = IqDecimator(decimation_, tune(*device, tuned));
                skip = settle;
            }
            void* buffers[] = {input.data()};
            int flags = 0;
            long long time = 0;
            const int count = device->readStream(stream.stream, buffers, chunk, flags, time, readTimeoutUs);
            if (count < 0 && count != SOAPY_SDR_TIMEOUT && count != SOAPY_SDR_OVERFLOW)
                throw std::runtime_error(std::string("The SDR stopped: ") + SoapySDR::errToStr(count));
            if (count <= 0) {
                if (Clock::now() >= deadline) throw std::runtime_error("Timed out waiting for I/Q data from the SDR.");
                continue;
            }
            deadline = Clock::now() + dataTimeout;
            const auto dropped = std::min(skip, static_cast<std::size_t>(count));
            skip -= dropped;
            output.clear();
            decimator.process(input.data() + 2 * dropped, static_cast<std::size_t>(count) - dropped, output);
            if (output.empty()) continue;
            const std::lock_guard<std::mutex> lock(mutex_);
            for (const float value : output)
                samples_.push_back(static_cast<std::int16_t>(std::lround(std::clamp(value * 32768.0f, -32768.0f, 32767.0f))));
            if (samples_.size() > limit)
                samples_.erase(samples_.begin(), samples_.end() - static_cast<std::ptrdiff_t>(limit));
            ready_ = true;
        }
    }

    const SoapySdrSettings settings_;
    std::atomic<bool> quit_{false};
    mutable std::mutex mutex_; // Guards everything below. Only the thread writes the rates, before it is ready.
    std::exception_ptr error_;
    bool ready_ = false;
    double hardwareRate_ = 0;
    int decimation_ = 0;
    SoapySDR::RangeList tuning_;
    CaptureSpectrum info_;
    std::int64_t target_, reportedCenter_ = 0;
    std::deque<std::int16_t> samples_;
    std::thread thread_;
};
}

bool soapySdrAvailable() { return true; }

std::vector<SoapySdrDevice> soapySdrDevices() {
    std::vector<SoapySdrDevice> devices;
    for (const auto& found : SoapySDR::Device::enumerate()) {
        SoapySDR::Kwargs arguments;
        for (const auto& [key, value] : found)
            // A label is only for display, availability changes, and a comma would split the value.
            if (key != "label" && key != "available" && value.find(',') == std::string::npos) arguments[key] = value;
        auto text = SoapySDR::KwargsToString(arguments);
        const auto label = found.find("label");
        devices.push_back({text, label == found.end() ? text : label->second});
    }
    return devices;
}

std::unique_ptr<TunableCapture> openSoapySdr(const SoapySdrSettings& settings) {
    return std::make_unique<SoapySdrCapture>(settings);
}
#else
bool soapySdrAvailable() { return false; }
std::vector<SoapySdrDevice> soapySdrDevices() { return {}; }
std::unique_ptr<TunableCapture> openSoapySdr(const SoapySdrSettings&) {
    throw std::runtime_error("This build of Morse Skimmer does not include SoapySDR.");
}
#endif
