// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "settings.h"
#include "spot_filter.h"
#include "stats.h"

#include <wx/socket.h>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <vector>

class SkimmerNetwork {
public:
    using Command = std::function<std::string(const std::string&)>;
    void configure(NetworkSettings config, OperatorSettings identity);
    void poll(const Command& command);
    void resetDxSession();
    const DxClusterStats& dxStats();
    void spot(const std::string& call, std::int64_t hz, int snr, int wpm, bool cq, bool de = false);
    void announceSelection(const std::string& call, std::int64_t hz);
    void spectrum(const Receiver::Spectrum& spectrum, ReceiverBand band, std::int64_t origin, int direction);
    bool listening() const { return listener_ != nullptr; }
    std::size_t users() const { return dxStats_.users.current; }

private:
    using Clock = std::chrono::steady_clock;
    enum class Login { Call, Password, Active };
    enum class Telnet { Data, Command, Option, Subnegotiation, SubCommand };
    struct Client {
        std::unique_ptr<wxSocketBase> socket;
        std::string call, input, output;
        Login login = Login::Call;
        Telnet telnet = Telnet::Data;
        unsigned char optionCommand = 0;
        bool closing = false, failed = false, afterCr = false, receiveSpots = true;
        Clock::time_point connected = Clock::now();
    };

    void clearDxSpots();
    void updateClientCounts();
    void input(Client& client, unsigned char ch, const Command& command);
    void line(Client& client, const Command& command);
    static void queue(Client& client, const std::string& text);
    static void negotiate(Client& client, unsigned char command, unsigned char option);

    NetworkSettings config_;
    OperatorSettings identity_;
    std::unique_ptr<wxSocketServer> listener_;
    std::unique_ptr<wxDatagramSocket> udp_;
    wxIPV4address destination_;
    std::vector<Client> clients_;
    DxClusterStats dxStats_;
    RecentDxSpots recentSpots_;
    std::deque<std::string> spotHistory_;
    Clock::time_point nextSpectrum_;
};
