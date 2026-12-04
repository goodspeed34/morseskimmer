// SPDX-License-Identifier: GPL-3.0-or-later
#include "tci.h"

#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace {
namespace net = boost::asio;
namespace beast = boost::beast;
namespace ws = beast::websocket;
using tcp = net::ip::tcp;
using namespace std::chrono_literals;

constexpr std::size_t headerSize = 64;
constexpr std::size_t payloadSize = 16384;
constexpr std::int64_t maxFrequency = 100000000000LL;
template <typename Rates>
bool containsRate(const Rates& rates, unsigned rate) {
    return std::find(rates.begin(), rates.end(), rate) != rates.end();
}

std::optional<std::int64_t> integer(std::string_view text) {
    std::int64_t value;
    const auto* end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
    return value;
}

std::uint32_t littleEndian(const unsigned char* bytes, unsigned size) {
    std::uint32_t result = 0;
    for (unsigned i = 0; i < size; ++i) result |= std::uint32_t(bytes[i]) << (8 * i);
    return result;
}

double sample(const unsigned char* bytes, unsigned width, bool floating) {
    const auto bits = littleEndian(bytes, width);
    if (floating) {
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return std::isfinite(value) ? value : 0;
    }
    const auto sign = std::int64_t{1} << (width * 8 - 1);
    return static_cast<double>((bits ^ sign) - sign) / sign;
}

std::int16_t pcm(double value) {
    return static_cast<std::int16_t>(std::lround(std::clamp(value * 32768, -32768.0, 32767.0)));
}
}

class TciSession {
public:
    TciSession() = default;

    TciSession(const TciSettings& settings, bool useIq)
        : iq(useIq), rx(std::to_string(settings.receiver)), vfo(rx + ",0"),
          receiver(static_cast<unsigned>(settings.receiver)), stream(iq ? "IQ" : "AUDIO") {}

    void start(const TciSettings& settings) {
        const int requested = iq ? settings.iqSampleRate : settings.afSampleRate;
        if (receiver > 1 || !validRate(requested))
            throw std::runtime_error("Invalid TCI receiver settings.");
        requestedRate = requested;
        connect(settings);
    }

    void connect(const TciEndpoint& endpoint) {
        if (endpoint.host.empty() || endpoint.host.find_first_of(" \t\r\n/?#") != std::string::npos || !endpoint.port)
            throw std::runtime_error("Enter a TCI host name or IP address and port.");
        auto host = endpoint.host;
        if (host.size() > 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
        const auto port = std::to_string(endpoint.port);
        address = (host.find(':') == std::string::npos ? host : "[" + host + "]") + ":" + port;
        deadline = std::chrono::steady_clock::now() + 4s;
        socket.read_message_max(headerSize + payloadSize);
        socket.set_option(ws::stream_base::timeout{4s, 30s, true});
        resolver.async_resolve(host, port, [this](auto error, auto endpoints) {
            if (!check(error, "resolve host")) return;
            beast::get_lowest_layer(socket).async_connect(endpoints, [this](auto ec, auto) {
                if (!check(ec, "connect")) return;
                socket.async_handshake(address, "/", [this](auto result) {
                    if (check(result, "open WebSocket")) receive();
                });
            });
        });
    }

    ~TciSession() {
        if (!socket.is_open() || !failure.empty()) return;
        // Give the stream stop and WebSocket close a bounded chance to reach the peer.
        try {
            closing = true;
            while (writes.size() > (writing ? 1u : 0u)) writes.pop_back();
            if (subscribed) send(stream + "_STOP:" + rx + ";");
            else if (!writing) socket.async_close(ws::close_code::normal, [](auto) {});
            io.restart();
            io.run_for(150ms);
        } catch (...) {
            // Destruction still closes the underlying connection.
        }
    }

    void service() {
        io.restart();
        for (int i = 0; i < 128 && io.poll_one(); ++i) {}
        if (!failure.empty()) throw std::runtime_error(failure);
        if (!ready() && std::chrono::steady_clock::now() >= deadline) {
            if (stream.empty())
                throw std::runtime_error("The TCI spot server at " + address + " did not send a ready message.");
            throw std::runtime_error("TCI timed out waiting for receiver data from " + address +
                                     ". Check that the radio and selected receiver are active in ExpertSDR.");
        }
    }

    bool ready() const { return stream.empty() ? serverReady : rate && (!iq || dds); }

    void send(std::string text) {
        if (writes.size() >= 32) throw std::runtime_error("The TCI command queue is full.");
        writes.push_back(std::move(text));
        if (!writing) writeNext();
    }

    void sendSpot(const std::string& call, std::int64_t hz, int snr, int wpm, bool cq, bool de) {
        // Leave room for receiver commands even if a burst of decodes arrives together.
        if (closing || !failure.empty() || writes.size() >= 24 || (!stream.empty() && !ready()) ||
            hz <= 0 || hz > maxFrequency || call.empty() || call.size() > 19 ||
            call.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/") != std::string::npos) return;
        constexpr std::uint32_t color = 0xffffc167;
        const auto comment = std::to_string(snr) + " dB " + std::to_string(wpm) + " WPM" +
                             (cq ? " CQ" : de ? " DE" : "");
        writes.push_back("SPOT:" + call + ",CW," + std::to_string(hz) + "," + std::to_string(color) + "," + comment + ";");
        if (ready() && !writing) writeNext();
    }

    std::deque<std::int16_t> samples;
    std::int64_t dds = 0, dial = 0;
    std::string modulation;
    int rate = 0;
    std::uint64_t revision = 0;
    const bool iq = false;
    const std::string rx, vfo;

private:
    bool validRate(unsigned rate) const {
        return iq ? containsRate(tciIqSampleRates, rate) : containsRate(tciAfSampleRates, rate);
    }

    static void upperCase(std::string& text) {
        for (char& ch : text) if (ch >= 'a' && ch <= 'z') ch -= 'a' - 'A';
    }

    bool check(beast::error_code error, const char* operation) {
        if (!error) return true;
        if (!closing && failure.empty()) {
            failure = std::string("TCI could not ") + operation + " at " + address +
                      " (error " + std::to_string(error.value()) + ").";
            if (error == net::error::host_not_found || error == net::error::host_not_found_try_again)
                failure += "\nThe host name could not be resolved. Check the TCI host name or IP address.";
            else if (error == net::error::connection_refused)
                failure += "\nThe connection was refused. Check that the TCI server is enabled and the port is correct.";
            else if (error == net::error::timed_out || error == beast::error::timeout)
                failure += "\nThe connection timed out. Check that the TCI server is running and reachable.";
        }
        return false;
    }

    void writeNext() {
        writing = true;
        socket.text(true);
        socket.async_write(net::buffer(writes.front()), [this](auto error, std::size_t) {
            writing = false;
            if (!check(error, "send command")) return;
            writes.pop_front();
            if (!writes.empty()) writeNext();
            else if (closing) socket.async_close(ws::close_code::normal, [](auto) {});
        });
    }

    void receive() {
        socket.async_read(message, [this](auto error, std::size_t length) {
            if (!check(error, "read from server")) return;
            const auto* bytes = static_cast<const unsigned char*>(message.data().data());
            if (!closing) {
                if (socket.got_text()) readText({reinterpret_cast<const char*>(bytes), length});
                else if (subscribed) readSamples(bytes, length);
            }
            message.consume(length);
            if (failure.empty() && !closing) receive();
        });
    }

    void readText(std::string_view text) {
        while (!text.empty()) {
            const auto end = text.find(';');
            if (end == std::string_view::npos) break;
            auto command = text.substr(0, end);
            text.remove_prefix(end + 1);
            const auto first = command.find_first_not_of(" \r\n\t");
            if (first == std::string_view::npos) continue;
            command.remove_prefix(first);
            const auto colon = command.find(':');
            std::string name(command.substr(0, colon));
            upperCase(name);
            if (name == "READY" && colon == std::string_view::npos && !serverReady) {
                serverReady = true;
                if (stream.empty()) {
                    if (!writes.empty() && !writing) writeNext();
                    continue;
                }
                send("VFO:" + vfo + ";");
                if (iq) {
                    send("DDS:" + rx + ";");
                } else {
                    send("MODULATION:" + rx + ";");
                    send("AUDIO_STREAM_CHANNELS:1;");
                    send("AUDIO_STREAM_SAMPLE_TYPE:float32;");
                }
                send(stream + "_SAMPLERATE:" + std::to_string(requestedRate) + ";");
                send(stream + "_START:" + rx + ";");
                subscribed = true;
            } else if (!stream.empty() && colon != std::string_view::npos) {
                const auto args = command.substr(colon + 1);
                if (name == "AUDIO_STREAM_CHANNELS" && (args == "1" || args == "2"))
                    audioChannels = args.front() - '0';
                else
                    readTuning(name, args);
            }
        }
    }

    void readTuning(std::string_view name, std::string_view args) {
        const auto split = args.find_last_of(',');
        if (split == std::string_view::npos) return;
        const auto address = args.substr(0, split);
        const auto argument = args.substr(split + 1);
        if (name == "MODULATION" && !iq && address == rx) {
            std::string mode(argument);
            upperCase(mode);
            if (modulation == mode) return;
            modulation = std::move(mode);
        } else if ((name == "DDS" && iq && address == rx) || (name == "VFO" && address == vfo)) {
            const auto value = integer(argument);
            if (!value || *value < 1 || *value > maxFrequency) return;
            auto& frequency = name == "DDS" ? dds : dial;
            if (frequency == *value) return;
            frequency = *value;
            if (iq && name == "VFO") return;
        } else {
            return;
        }
        samples.clear();
        ++revision;
    }

    void readSamples(const unsigned char* packet, std::size_t size) {
        if (size < headerSize) return;
        const auto word = [packet](unsigned index) { return littleEndian(packet + 4 * index, 4); };
        if (word(0) != receiver || word(6) != (iq ? 0u : 1u) || word(3) != 0) return;
        constexpr unsigned widths[] = {2, 3, 4, 4};
        const auto format = word(2);
        const auto length = word(5);
        if (format >= std::size(widths) || !length) return;
        const auto width = widths[format];
        const auto payload = size - headerSize;
        if (length > payload / width || (payload != payloadSize && payload % width)) return;
        const auto declaredChannels = word(7);
        const auto channels = declaredChannels ? declaredChannels : iq ? 2u : audioChannels;
        if (channels != 2 && (channels != 1 || iq)) return;

        // Older servers may put a frame count in length and omit channels.
        // Some servers send the whole fixed-size data area declared in the spec.
        auto scalarCount = static_cast<std::size_t>(length);
        if (channels == 2 && payload / width == scalarCount * 2 && (payload != payloadSize || !declaredChannels))
            scalarCount *= 2;
        if (scalarCount % channels || (scalarCount * width != payload && payload != payloadSize)) return;
        const auto frequency = word(1);
        if (!(iq ? supportsTciIqCaptureRate(frequency) : validRate(frequency))) {
            failure = "The TCI server sent an unsupported sample rate.";
            return;
        }
        if (rate && static_cast<unsigned>(rate) != frequency) {
            if (!iq) {
                failure = "The TCI server changed its sample rate. Restart the receiver to use the new rate.";
                return;
            }
            samples.clear();
            ++revision;
        }
        if (iq && !dds) return;
        rate = static_cast<int>(frequency);
        const unsigned outputChannels = iq ? 2 : 1;
        const auto limit = static_cast<std::size_t>(rate / 4) * outputChannels;
        const auto count = scalarCount / channels * outputChannels;
        while (!samples.empty() && samples.size() + count > limit) samples.pop_front();

        // If a server sends stereo AF, use its left channel with VFO A.
        const auto* data = packet + headerSize;
        for (std::size_t i = 0; i < scalarCount; i += channels, data += channels * width) {
            samples.push_back(pcm(sample(data, width, format == 3)));
            if (iq) samples.push_back(pcm(sample(data + width, width, format == 3)));
        }
    }

    const unsigned receiver = 0;
    const std::string stream;
    // These buffers must outlive outstanding WebSocket operations.
    beast::flat_buffer message;
    std::deque<std::string> writes;
    net::io_context io;
    tcp::resolver resolver{io};
    ws::stream<beast::tcp_stream> socket{io};
    std::string address, failure;
    std::chrono::steady_clock::time_point deadline;
    int requestedRate = 0;
    unsigned audioChannels = 2;
    bool serverReady = false, subscribed = false, writing = false, closing = false;
};

TciCapture::TciCapture(const TciSettings& settings, bool iq)
    : session_(std::make_unique<TciSession>(settings, iq)) {
    session_->start(settings);
}
TciCapture::~TciCapture() = default;

void TciCapture::service() { session_->service(); }
bool TciCapture::ready() const { return session_->ready(); }

std::size_t TciCapture::read(std::int16_t* output, std::size_t frames) {
    auto& samples = session_->samples;
    const std::size_t channels = session_->iq ? 2 : 1;
    frames = std::min(frames, samples.size() / channels);
    for (std::size_t i = 0; i < frames * channels; ++i) {
        output[i] = samples.front();
        samples.pop_front();
    }
    return frames;
}

std::int64_t TciCapture::centerFrequency() const { return session_->dds; }
std::int64_t TciCapture::dialFrequency() const { return session_->dial; }
int TciCapture::sampleRate() const { return session_->rate; }
const std::string& TciCapture::modulation() const { return session_->modulation; }
std::uint64_t TciCapture::tuningRevision() const { return session_->revision; }

void TciCapture::requestFrequency(std::int64_t hz) {
    if (!ready()) throw std::runtime_error("The TCI receiver is still connecting.");
    if (hz < 0 || hz > maxFrequency) throw std::runtime_error("Invalid TCI dial frequency.");
    auto command = "VFO:" + session_->vfo;
    if (hz) command += "," + std::to_string(hz);
    session_->send(command + ";");
}

void TciCapture::sendSpot(const std::string& call, std::int64_t hz, int snr, int wpm, bool cq, bool de) {
    session_->sendSpot(call, hz, snr, wpm, cq, de);
}

TciSpotClient::TciSpotClient(const TciEndpoint& endpoint) : session_(std::make_unique<TciSession>()) {
    session_->connect(endpoint);
}
TciSpotClient::~TciSpotClient() = default;

void TciSpotClient::service() { session_->service(); }
bool TciSpotClient::ready() const { return session_->ready(); }

void TciSpotClient::sendSpot(const std::string& call, std::int64_t hz, int snr, int wpm, bool cq, bool de) {
    session_->sendSpot(call, hz, snr, wpm, cq, de);
}
