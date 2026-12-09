// SPDX-License-Identifier: GPL-3.0-or-later
#include "spy_server.h"

#include <utility>
#include <boost/asio.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
namespace net = boost::asio;
using net::ip::tcp;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

// SpyServer 2.0 wire fields are little-endian. The high word of the
// message type carries the server's digital gain for I/Q packets.
constexpr std::uint32_t protocol = (2u << 24) | 1700;
constexpr std::size_t maxBody = 1u << 20;
enum Command : std::uint32_t { Hello = 0, SetSetting = 2 };
enum Setting : std::uint32_t { StreamMode = 0, StreamEnabled = 1, IqFormat = 100,
                               IqFrequency = 101, IqDecimation = 102 };
enum Message : unsigned { DeviceInfo = 0, ClientSync = 1, Iq8 = 100, Iq16, Iq24, IqFloat };

std::uint32_t readWord(const unsigned char* data, unsigned width = 4) {
    std::uint32_t result = 0;
    for (unsigned i = 0; i < width; ++i) result |= std::uint32_t(data[i]) << (8 * i);
    return result;
}

void appendWord(std::vector<unsigned char>& data, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) data.push_back(static_cast<unsigned char>(value >> (i * 8)));
}

double sampleValue(const unsigned char* data, unsigned type) {
    if (type == Iq8) return (static_cast<int>(*data) - 128) * 256;
    if (type == IqFloat) {
        const auto bits = readWord(data);
        float sample;
        std::memcpy(&sample, &bits, sizeof(sample));
        return std::isfinite(sample) ? 32768.0 * sample : 0;
    }
    const unsigned width = type == Iq16 ? 2 : 3;
    const auto bits = readWord(data, width);
    const auto sign = 1u << (8 * width - 1);
    const auto signedValue = static_cast<int>(bits ^ sign) - static_cast<int>(sign);
    return type == Iq16 ? signedValue : signedValue / 256.0;
}
}

struct SpyServerCapture::Session {
    explicit Session(const SpyServerSettings& settings) : initialCenter(settings.centerHz) {
        auto host = settings.host;
        if (host.size() > 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
        if (host.empty() || host.find_first_of(" \t\r\n/?#") != std::string::npos || !settings.port)
            throw std::runtime_error("Enter a SpyServer host name or IP address and port.");
        const auto port = std::to_string(settings.port);
        endpoint = (host.find(':') == std::string::npos ? host : "[" + host + "]") + ":" + port;
        resolver.async_resolve(host, port, [this](auto error, auto addresses) {
            require(error, "resolve");
            net::async_connect(socket, addresses, [this](auto result, auto) {
                require(result, "connect to");
                std::vector<unsigned char> hello;
                appendWord(hello, protocol);
                constexpr std::string_view name = "Morse Skimmer";
                hello.insert(hello.end(), name.begin(), name.end());
                send(Hello, hello);
                readHeader();
            });
        });
    }

    void require(boost::system::error_code error, const char* operation) const {
        if (error) throw std::runtime_error(std::string("Could not ") + operation + " SpyServer at " +
                                           endpoint + ": " + error.message());
    }

    void send(Command command, const std::vector<unsigned char>& payload) {
        if (outgoing.size() >= 32) throw std::runtime_error("The SpyServer command queue is full.");
        auto& frame = outgoing.emplace_back();
        appendWord(frame, command);
        appendWord(frame, static_cast<std::uint32_t>(payload.size()));
        frame.insert(frame.end(), payload.begin(), payload.end());
        if (outgoing.size() == 1) writeNext();
    }

    void writeNext() {
        net::async_write(socket, net::buffer(outgoing.front()), [this](auto error, std::size_t) {
            require(error, "send commands to");
            outgoing.pop_front();
            if (!outgoing.empty()) writeNext();
        });
    }

    void set(Setting setting, std::uint32_t value) {
        std::vector<unsigned char> payload;
        appendWord(payload, setting);
        appendWord(payload, value);
        send(SetSetting, payload);
    }

    void readHeader() {
        net::async_read(socket, net::buffer(header), [this](auto error, std::size_t) {
            require(error, "receive from");
            if ((readWord(header.data()) >> 16) != (protocol >> 16))
                throw std::runtime_error("This endpoint is not a compatible SpyServer 2.0 server.");
            const auto size = readWord(header.data() + 16);
            if (size > maxBody) throw std::runtime_error("SpyServer sent an oversized message.");
            body.resize(size);
            net::async_read(socket, net::buffer(body), [this](auto result, std::size_t) {
                require(result, "receive from");
                handleMessage();
                readHeader();
            });
        });
    }

    std::uint32_t field(unsigned index) const { return readWord(body.data() + 4 * index); }

    void handleMessage() {
        const auto message = readWord(header.data() + 4);
        const unsigned type = message & 0xffff;
        if (type == DeviceInfo) {
            if (body.size() < 48 || !field(0)) throw std::runtime_error("SpyServer has no available SDR device.");
            maximumRate = field(2);
            maximumStage = field(4);
            deviceLow = field(7);
            deviceHigh = field(8);
            minimumStage = field(10);
            forcedFormat = field(11);
        } else if (type == ClientSync) {
            if (body.size() < 36) throw std::runtime_error("SpyServer sent incomplete tuning information.");
            control = field(0) != 0;
            const auto center = field(3);
            if (center != info.centerHz) samples.clear();
            info.centerHz = center;
            iqLow = field(5);
            iqHigh = field(6);
            synchronized = true;
        } else if (type >= Iq8 && type <= IqFloat && configured) {
            readIq(type, message >> 16);
        }
        if (!configured && maximumRate && synchronized) configure();
    }

    bool canTune(std::int64_t hz) const {
        return hz > 0 && ((hz >= iqLow && hz <= iqHigh) ||
                         (control && hz >= deviceLow && hz <= deviceHigh));
    }

    void requestFrequency(std::int64_t hz) {
        if (!canTune(hz)) throw std::runtime_error("The frequency is outside the tuning range allowed by SpyServer.");
        if (hz != info.centerHz) set(IqFrequency, static_cast<std::uint32_t>(hz));
    }

    void configure() {
        unsigned stage = minimumStage;
        const auto last = std::min(maximumStage, 31u);
        while (stage < last && (maximumRate >> stage) > maxSpyServerSampleRate) ++stage;
        if (stage > last || (maximumRate >> stage) < 8000 || (maximumRate >> stage) > maxSpyServerSampleRate)
            throw std::runtime_error("SpyServer offers no I/Q sample rate between 8 and 384 kHz.");
        if (forcedFormat > 4) throw std::runtime_error("SpyServer requires an unsupported I/Q sample format.");
        info.sampleRate = static_cast<int>(maximumRate >> stage);
        set(IqFormat, forcedFormat ? forcedFormat : 2);
        set(IqDecimation, stage);
        if (initialCenter) requestFrequency(initialCenter);
        set(StreamMode, 1);
        set(StreamEnabled, 1);
        configured = true;
        deadline = Clock::now() + 8s;
    }

    void readIq(unsigned type, unsigned gainDb) {
        const unsigned width = type - Iq8 + 1;
        if (body.size() % (width * 2)) throw std::runtime_error("SpyServer sent an incomplete I/Q sample.");
        if (body.empty() || (initialCenter && initialCenter != info.centerHz)) return;
        initialCenter = 0;
        const double scale = std::pow(10.0, -static_cast<double>(gainDb) / 20.0);
        const auto limit = static_cast<std::size_t>(info.sampleRate) * 2;
        const auto incoming = body.size() / width;
        const auto keep = std::min(incoming, limit);
        while (samples.size() + keep > limit) {
            samples.pop_front();
            samples.pop_front();
        }
        for (auto offset = (incoming - keep) * width; offset < body.size(); offset += width)
            samples.push_back(static_cast<std::int16_t>(std::lround(std::clamp(
                sampleValue(body.data() + offset, type) * scale, -32768.0, 32767.0))));
        ready = true;
        deadline = Clock::now() + 8s;
    }

    void service() {
        io.restart();
        for (int i = 0; i < 32 && io.poll_one(); ++i) {}
        if (Clock::now() >= deadline) {
            if (configured && initialCenter && initialCenter != info.centerHz)
                throw std::runtime_error("SpyServer did not confirm the requested center frequency.");
            throw std::runtime_error("Timed out waiting for SpyServer I/Q data from " + endpoint + ".");
        }
    }

    net::io_context io;
    tcp::resolver resolver{io};
    tcp::socket socket{io};
    std::string endpoint;
    Clock::time_point deadline = Clock::now() + 8s;
    std::array<unsigned char, 20> header{};
    std::vector<unsigned char> body;
    std::deque<std::vector<unsigned char>> outgoing;
    std::deque<std::int16_t> samples;
    CaptureSpectrum info;
    std::uint32_t initialCenter, maximumRate = 0, minimumStage = 0, maximumStage = 0, forcedFormat = 0;
    std::uint32_t deviceLow = 0, deviceHigh = 0, iqLow = 0, iqHigh = 0;
    bool control = false, synchronized = false, configured = false, ready = false;
};

SpyServerCapture::SpyServerCapture(const SpyServerSettings& settings) : session_(std::make_unique<Session>(settings)) {}
SpyServerCapture::~SpyServerCapture() = default;
void SpyServerCapture::service() { session_->service(); }
bool SpyServerCapture::ready() const { return session_->ready; }
bool SpyServerCapture::canTune(std::int64_t hz) const { return session_->canTune(hz); }
void SpyServerCapture::requestFrequency(std::int64_t hz) { session_->requestFrequency(hz); }
CaptureSpectrum SpyServerCapture::spectrumInfo() { return session_->info; }

std::size_t SpyServerCapture::read(std::int16_t* output, std::size_t frames) {
    auto& samples = session_->samples;
    frames = std::min(frames, samples.size() / 2);
    for (std::size_t i = 0; i < frames * 2; ++i) {
        output[i] = samples.front();
        samples.pop_front();
    }
    return frames;
}
