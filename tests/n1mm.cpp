// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/radio.h"

#include <boost/asio.hpp>

#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
}

int main() {
    try {
        namespace net = boost::asio;
        using net::ip::udp;
        using namespace std::chrono_literals;
        net::io_context context;
        udp::socket probe(context, {udp::v4(), 0});
        const udp::endpoint destination(net::ip::address_v4::loopback(), probe.local_endpoint().port());
        probe.close();
        udp::socket sender(context, udp::v4());
        const auto send = [&](std::string_view packet) { sender.send_to(net::buffer(packet), destination); };
        RadioSettings settings;
        settings.backend = RadioBackend::N1mm;
        settings.n1mmPort = destination.port();
        settings.n1mmRadio = 2;
        N1mmRadio radio(settings);
        const auto now = std::chrono::steady_clock::now();
        check(radio.poll(now) == 0, "The dial starts unknown.");
        send("<contactinfo><app>N1MM</app><Freq>181234</Freq></contactinfo>");
        send("<RadioInfo><app>N1MM</app><RadioNr>1</RadioNr><Freq>181234</Freq></RadioInfo>");
        check(radio.poll(now) == 0, "Unrelated packets and the other radio are ignored.");
        send("<?xml version=\"1.0\" encoding=\"utf-8\"?>"
             "<RadioInfo><app>N1MM</app><RadioNr>2</RadioNr><Freq> 712345 </Freq>"
             "<TXFreq>712560</TXFreq><IsSplit>True</IsSplit></RadioInfo>");
        check(radio.poll(now) == 7123450, "The selected radio uses RX frequency in hertz even in split mode.");
        send("<RadioInfo><app>N1MM</app><RadioNr>2</RadioNr><Freq>2100000</Bad></RadioInfo>");
        send("<RadioInfo><app>N1MM</app><RadioNr>2</RadioNr><Freq>99999999999999999999</Freq></RadioInfo>");
        check(radio.poll(now + 10s) == 7123450, "Invalid broadcasts leave the last valid frequency alone.");
        check(radio.poll(now + 30s) == 0, "Stale broadcasts expire.");
        send("<RadioInfo><app>N1MM</app><RadioNr>2</RadioNr><Freq>1402500</Freq></RadioInfo>");
        check(radio.poll(now + 31s) == 14025000, "A fresh broadcast restores the dial.");
        send("<RadioInfo><app>N1MM</app><RadioNr>2</RadioNr><IsConnected>False</IsConnected></RadioInfo>");
        check(radio.poll(now + 32s) == 0, "A disconnected radio clears the dial.");

        bool rejected = false;
        try { radioFrequency(settings, 7025000); }
        catch (const std::runtime_error&) { rejected = true; }
        check(rejected, "Tuning through N1MM UDP is rejected.");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
