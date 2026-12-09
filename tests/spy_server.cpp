// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/spy_server.h"

#include <utility>
#include <boost/asio.hpp>

#include <array>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
namespace net = boost::asio;
using net::ip::tcp;
using namespace std::chrono_literals;

constexpr std::uint32_t version = 0x020006a4;
constexpr std::uint32_t initialHz = 14025000, requestedHz = 14030000, retunedHz = 14032000;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::uint32_t readWord(tcp::socket& socket) {
    std::array<unsigned char, 4> bytes;
    net::read(socket, net::buffer(bytes));
    return bytes[0] | (std::uint32_t(bytes[1]) << 8) | (std::uint32_t(bytes[2]) << 16) |
           (std::uint32_t(bytes[3]) << 24);
}

template <std::size_t N>
void writeWords(tcp::socket& socket, const std::array<std::uint32_t, N>& words) {
    std::array<unsigned char, N * 4> bytes;
    for (std::size_t i = 0; i < N; ++i)
        for (unsigned j = 0; j < 4; ++j) bytes[i * 4 + j] = static_cast<unsigned char>(words[i] >> (8 * j));
    net::write(socket, net::buffer(bytes));
}

void expectSetting(tcp::socket& socket, unsigned setting, unsigned value) {
    require(readWord(socket) == 2 && readWord(socket) == 8 && readWord(socket) == setting &&
            readWord(socket) == value, "Unexpected SpyServer command.");
}

void sync(tcp::socket& socket, std::uint32_t center) {
    writeWords(socket, std::array<std::uint32_t, 5>{version, 1, 0, 0, 36});
    writeWords(socket, std::array<std::uint32_t, 9>{0, 0, initialHz, center, center,
               14020000, 14035000, 14020000, 14035000});
}

void mockServer(tcp::acceptor& listener) {
    auto socket = listener.accept();
    require(readWord(socket) == 0, "Expected a SpyServer greeting.");
    const auto size = readWord(socket);
    require(size == 17 && readWord(socket) == version, "Unexpected SpyServer greeting version.");
    std::array<char, 13> name;
    net::read(socket, net::buffer(name));
    require(std::string_view(name.data(), name.size()) == "Morse Skimmer", "Wrong SpyServer client name.");
    writeWords(socket, std::array<std::uint32_t, 5>{version, 0, 0, 0, 48});
    writeWords(socket, std::array<std::uint32_t, 12>{2, 12345, 768000, 660000, 4, 0, 0,
               100000, 30000000, 16, 0, 1});
    sync(socket, initialHz);
    expectSetting(socket, 100, 1);
    expectSetting(socket, 102, 1);
    expectSetting(socket, 101, requestedHz);
    expectSetting(socket, 0, 1);
    expectSetting(socket, 1, 1);
    writeWords(socket, std::array<std::uint32_t, 5>{version, 100, 1, 0, 2});
    const std::array<unsigned char, 2> oldIq{255, 255};
    net::write(socket, net::buffer(oldIq));
    sync(socket, requestedHz);
    writeWords(socket, std::array<std::uint32_t, 5>{version, 100, 1, 1, 4});
    const std::array<unsigned char, 4> iq{129, 126, 255, 0};
    net::write(socket, net::buffer(iq.data(), 1));
    net::write(socket, net::buffer(iq.data() + 1, 3));
    expectSetting(socket, 101, retunedHz);
    sync(socket, retunedHz);
    writeWords(socket, std::array<std::uint32_t, 6>{version, 101, 1, 2, 4, 0xf83003e8});
    expectSetting(socket, 101, requestedHz);
    writeWords(socket, std::array<std::uint32_t, 5>{version, 101, 1, 3, (1u << 20) + 1});
    // Wait for the client to close so the oversized frame is the observed error.
    std::array<unsigned char, 1> data;
    boost::system::error_code error;
    socket.read_some(net::buffer(data), error);
}

template <typename Predicate>
void waitFor(SpyServerCapture& capture, Predicate condition) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    do {
        capture.service();
        if (condition()) return;
        std::this_thread::sleep_for(2ms);
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error("Timed out waiting for the SpyServer mock.");
}

void testCapture() {
    net::io_context io;
    tcp::acceptor listener(io, {net::ip::address_v4::loopback(), 0});
    auto server = std::async(std::launch::async, [&] { mockServer(listener); });
    {
        SpyServerCapture capture({"127.0.0.1", listener.local_endpoint().port(), requestedHz});
        waitFor(capture, [&] { return capture.ready(); });
        require(!(capture.spectrumInfo() != CaptureSpectrum{requestedHz, 384000}), "Unexpected SpyServer stream metadata.");
        std::array<std::int16_t, 4> samples{};
        require(capture.read(samples.data(), 2) == 2 &&
                samples == std::array<std::int16_t, 4>{256, -512, 32512, -32768},
                "Unexpected SpyServer unsigned I/Q conversion or stale samples.");
        require(!capture.canTune(14500000), "SpyServer client can tune outside the permitted slice.");
        capture.requestFrequency(retunedHz);
        waitFor(capture, [&] { return capture.read(samples.data(), 1) == 1; });
        require(capture.spectrumInfo().centerHz == retunedHz && samples[0] == 1000 && samples[1] == -2000,
                "Unexpected SpyServer retune or signed I/Q conversion.");
        capture.requestFrequency(requestedHz);
        bool rejected = false;
        try {
            waitFor(capture, [] { return false; });
        } catch (const std::runtime_error& error) {
            rejected = std::string_view(error.what()).find("oversized") != std::string_view::npos;
        }
        require(rejected, "SpyServer accepted an oversized frame.");
    }
    server.get();
}
}

int main() {
    try {
        testCapture();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
