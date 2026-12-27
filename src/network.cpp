// SPDX-License-Identifier: GPL-3.0-or-later
#include "network.h"
#include "version.h"

#include <wx/datetime.h>
#include <wx/intl.h>
#include <algorithm>
#include <cmath>
#include <ctime>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace {
constexpr unsigned char telnetIac = 255, telnetDo = 253, telnetDont = 254,
                        telnetWill = 251, telnetWont = 252, telnetEcho = 1;

std::string withoutControls(std::string value) {
    for (auto& ch : value) if (static_cast<unsigned char>(ch) < 32 || ch == 127) ch = ' ';
    return value;
}

std::string xmlText(const std::string& value) {
    std::string result;
    for (const char c : withoutControls(value)) {
        switch (c) {
        case '&': result += "&amp;"; break;
        case '<': result += "&lt;"; break;
        case '>': result += "&gt;"; break;
        default: result += c; break;
        }
    }
    return result;
}

std::string timeZ(const char* format) {
    return wxDateTime::Now().Format(format, wxDateTime::UTC).ToStdString();
}

std::string historyDate(const wxDateTime& date) {
    std::tm calendar{};
    calendar.tm_mday = date.GetDay(wxDateTime::UTC);
    calendar.tm_mon = date.GetMonth(wxDateTime::UTC);
    calendar.tm_year = date.GetYear(wxDateTime::UTC) - 1900;
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::put_time(&calendar, "%d-%b-%Y");
    return out.str();
}

std::string prompt(const std::string& call) {
    return call + " de SKIMMER " + timeZ("%Y-%m-%d %H:%M") + "Z MorseSkimmer >\r\n";
}
}

void SkimmerNetwork::configure(NetworkSettings config, OperatorSettings identity) {
    if (config.telnet) {
        if (config.requirePassword && config.password.empty())
            throw std::runtime_error("Enter the Telnet password or disable its requirement.");
        if (config.commands && config.bindAddress != "127.0.0.1" && config.bindAddress != "localhost" &&
            !config.requirePassword)
            throw std::runtime_error("Require a password to enable SKIMMER commands on a non-local listener.");
        if (config.commands && config.restrictUser && !plausibleCall(normalizeCall(config.commandUser)))
            throw std::runtime_error("Enter a valid callsign for the restricted SKIMMER user.");
    }
    config.commandUser = normalizeCall(std::move(config.commandUser));
    const bool listenerChanged = !listener_ || config.port != config_.port ||
                                 config.bindAddress != config_.bindAddress;
    std::unique_ptr<wxSocketServer> listener;
    if (config.telnet && listenerChanged) {
        wxIPV4address address;
        if (config.bindAddress.empty() || !address.Hostname(wxString::FromUTF8(config.bindAddress)) ||
            !address.Service(static_cast<unsigned short>(config.port)))
            throw std::runtime_error("Invalid IPv4 address or port for the Telnet listener.");
        wxSocketFlags flags = wxSOCKET_NOWAIT;
#ifndef _WIN32
        flags |= wxSOCKET_REUSEADDR;
#endif
        listener = std::make_unique<wxSocketServer>(address, flags);
        if (!listener->IsOk())
            throw std::runtime_error(wxString::Format(
                _("Could not open Telnet on %s:%d. Check the address or choose another port."),
                wxString::FromUTF8(config.bindAddress), config.port).ToStdString(wxConvUTF8));
        listener->Notify(false);
    }
    wxIPV4address destination;
    std::unique_ptr<wxDatagramSocket> udp;
    if (config.spectrum) {
        if (config.spectrumName.empty() || config.destination.empty() ||
            !destination.Hostname(wxString::FromUTF8(config.destination)) ||
            !destination.Service(static_cast<unsigned short>(config.destinationPort)))
            throw std::runtime_error("Enter a source name and a valid UDP destination.");
        if (!udp_) {
            wxIPV4address local;
            local.AnyAddress();
            local.Service(static_cast<unsigned short>(0));
            udp = std::make_unique<wxDatagramSocket>(local, wxSOCKET_NOWAIT);
            if (!udp->IsOk()) throw std::runtime_error("Could not open the UDP spectrum socket.");
            udp->Notify(false);
        }
    }
    if (!config.telnet || listenerChanged ||
        std::tie(config.requirePassword, config.password, config.commands, config.restrictUser, config.commandUser) !=
        std::tie(config_.requirePassword, config_.password, config_.commands, config_.restrictUser, config_.commandUser))
        clients_.clear();
    if (!config.telnet) listener_.reset();
    else if (listener) listener_ = std::move(listener);
    if (!config.spectrum) udp_.reset();
    else if (udp) udp_ = std::move(udp);
    destination_ = destination;
    if (identity.callsign != identity_.callsign || config.cqOnly != config_.cqOnly) clearDxSpots();
    identity_ = std::move(identity);
    config_ = std::move(config);
    updateClientCounts();
}

void SkimmerNetwork::clearDxSpots() {
    recentSpots_.clear();
    spotHistory_.clear();
}

void SkimmerNetwork::resetDxSession() {
    clearDxSpots();
    dxStats_ = {};
    updateClientCounts();
}

const DxClusterStats& SkimmerNetwork::dxStats() {
    const auto now = Clock::now();
    dxStats_.expire(now);
    dxStats_.port = listening() ? config_.port : 0;
    dxStats_.cqOnly = config_.cqOnly;
    dxStats_.historySize = spotHistory_.size();
    dxStats_.cacheSize = recentSpots_.size(now);
    return dxStats_;
}

void SkimmerNetwork::updateClientCounts() {
    std::size_t users = 0, subscribers = 0;
    for (const auto& client : clients_) {
        if (client.login != Login::Active || client.closing || client.failed) continue;
        ++users;
        if (client.receiveSpots) ++subscribers;
    }
    dxStats_.users.update(users);
    dxStats_.subscribers.update(subscribers);
}

void SkimmerNetwork::queue(Client& client, const std::string& text) {
    if (client.output.size() + text.size() > 16384) client.failed = true;
    else client.output += text;
}

void SkimmerNetwork::negotiate(Client& client, unsigned char command, unsigned char option) {
    queue(client, {static_cast<char>(telnetIac), static_cast<char>(command), static_cast<char>(option)});
}

void SkimmerNetwork::poll(const Command& command) {
    if (!listener_) return;
    if (auto accepted = std::unique_ptr<wxSocketBase>(listener_->Accept(false))) {
        if (clients_.size() < 16) {
            accepted->Notify(false);
            accepted->SetFlags(wxSOCKET_NOWAIT);
            auto& client = clients_.emplace_back();
            client.socket = std::move(accepted);
            queue(client, "Welcome to the Morse Skimmer Telnet cluster port!\r\n");
            if (!identity_.callsign.empty()) {
                std::string greeting = "Morse Skimmer " MS_VERSION " is operated by ";
                if (!identity_.name.empty()) greeting += identity_.name + ", ";
                greeting += identity_.callsign;
                if (!identity_.qth.empty()) greeting += " in " + identity_.qth;
                if (!identity_.grid.empty()) greeting += " (" + identity_.grid + ")";
                queue(client, withoutControls(std::move(greeting)) + "\r\n");
            }
            queue(client, "Please enter your callsign: ");
        }
    }
    for (auto& client : clients_) {
        if (client.login != Login::Active && Clock::now() - client.connected > std::chrono::minutes(1))
            client.failed = true;
        if (!client.socket->IsConnected()) client.failed = true;
        if (!client.failed && !client.closing && client.socket->WaitForRead(0, 0)) {
            unsigned char data[768];
            client.socket->Read(data, sizeof(data));
            const auto read = client.socket->LastReadCount();
            if (read == 0 && client.socket->LastError() != wxSOCKET_WOULDBLOCK) client.failed = true;
            for (std::size_t i = 0; i < read && !client.failed && !client.closing; ++i)
                input(client, data[i], command);
        }
        if (!client.failed && !client.output.empty() && client.socket->WaitForWrite(0, 0)) {
            client.socket->Write(client.output.data(), client.output.size());
            client.output.erase(0, client.socket->LastWriteCount());
            if (client.socket->Error() && client.socket->LastError() != wxSOCKET_WOULDBLOCK)
                client.failed = true;
        }
    }
    clients_.erase(std::remove_if(clients_.begin(), clients_.end(), [](const Client& client) {
        return client.failed || (client.closing && client.output.empty());
    }), clients_.end());
    updateClientCounts();
}

void SkimmerNetwork::input(Client& client, unsigned char ch, const Command& command) {
    switch (client.telnet) {
    case Telnet::Command:
        client.telnet = Telnet::Data;
        switch (ch) {
        case 250: client.telnet = Telnet::Subnegotiation; return; // SB
        case telnetWill:
        case telnetWont:
        case telnetDo:
        case telnetDont:
            client.optionCommand = ch;
            client.telnet = Telnet::Option;
            return;
        case 246: queue(client, "[Morse Skimmer is here]\r\n"); return; // AYT
        case 247: // EC
            if (!client.input.empty()) client.input.pop_back();
            return;
        case 248: client.input.clear(); return; // EL
        default: return;
        }
    case Telnet::Option:
        if (client.optionCommand == telnetWill) negotiate(client, telnetDont, ch);
        if (client.optionCommand == telnetDo && (ch != telnetEcho || client.login != Login::Password))
            negotiate(client, telnetWont, ch);
        client.telnet = Telnet::Data;
        return;
    case Telnet::Subnegotiation:
        if (ch == telnetIac) client.telnet = Telnet::SubCommand;
        return;
    case Telnet::SubCommand:
        client.telnet = ch == 240 ? Telnet::Data : Telnet::Subnegotiation;
        return;
    case Telnet::Data: break;
    }
    if (ch == telnetIac) {
        client.telnet = Telnet::Command;
        return;
    }
    if (client.afterCr) {
        client.afterCr = false;
        if (ch == '\n' || ch == '\0') return;
    }
    if (ch == '\r' || ch == '\n') {
        client.afterCr = ch == '\r';
        if (!client.input.empty() || client.login == Login::Active) line(client, command);
        client.input.clear();
    } else if (ch == 4 && client.input.empty()) {
        queue(client, "CU AGN!\r\n");
        client.closing = true;
    } else if (ch == 8 || ch == 127) {
        if (!client.input.empty()) client.input.pop_back();
    } else if (ch == '\t' || ch >= 32) {
        if (client.input.size() >= 512) client.failed = true;
        else client.input += static_cast<char>(ch);
    }
}

void SkimmerNetwork::line(Client& client, const Command& command) {
    if (client.login == Login::Call) {
        client.call = normalizeCall(client.input);
        if (!plausibleCall(client.call)) { queue(client, "Please enter a valid callsign: "); return; }
        if (config_.requirePassword) {
            client.login = Login::Password;
            negotiate(client, telnetWill, telnetEcho);
            queue(client, "Please enter your password: ");
            return;
        }
        client.login = Login::Active;
        queue(client, prompt(client.call));
        return;
    }
    if (client.login == Login::Password) {
        if (client.input != config_.password) {
            queue(client, "Incorrect password.\r\n");
            client.closing = true;
        } else {
            client.login = Login::Active;
            negotiate(client, telnetWont, telnetEcho);
            queue(client, prompt(client.call));
        }
        return;
    }
    const auto line = normalizeCall(client.input);
    if (line == "BYE" || line == "QUIT") {
        queue(client, "CU AGN!\r\n");
        client.closing = true;
        return;
    }
    std::istringstream arguments(line);
    arguments.imbue(std::locale::classic());
    std::string verb;
    arguments >> verb;
    if (verb == "SH/DX" || verb == "SHOW/DX") {
        int count = static_cast<int>(spotHistory_.size());
        if (!(arguments >> std::ws).eof() &&
            (!(arguments >> count) || count < 1 || !(arguments >> std::ws).eof())) {
            queue(client, "Usage: SH/DX [count]\r\n");
        } else {
            dxStats_.record(DxClusterStats::HistoryRequest, Clock::now());
            for (auto spot = spotHistory_.rbegin(); spot != spotHistory_.rend() && count-- > 0; ++spot)
                queue(client, *spot);
        }
    } else if (line == "SET/DX" || line == "SET/NODX" || line == "UNSET/DX") {
        client.receiveSpots = line == "SET/DX";
        queue(client, client.receiveSpots ? "DX spots enabled.\r\n" : "DX spots disabled.\r\n");
    } else if (line.rfind("SKIMMER/", 0) == 0) {
        if (config_.commands && (!config_.restrictUser || config_.commandUser == client.call)) {
            const auto response = command(line);
            if (!response.empty()) queue(client, response + "\r\n");
        } else queue(client, "SKIMMER commands are disabled for this user.\r\n");
    } else if (!line.empty()) {
        queue(client, "Commands: SH/DX [count], BYE");
        if (config_.commands)
            queue(client, ", SKIMMER/SETT, SKIMMER/START, SKIMMER/STOP, SKIMMER/QSY, SKIMMER/LO_FREQ, SKIMMER/STATUS");
        queue(client, "\r\n");
    }
    queue(client, prompt(client.call));
}

void SkimmerNetwork::spot(const std::string& call, std::int64_t hz, int snr, int wpm, bool cq, bool de) {
    if (!listener_) return;
    const auto now = Clock::now();
    if (identity_.callsign.empty() || hz <= 0) {
        dxStats_.record(DxClusterStats::MissingInfo, now);
        return;
    }
    if (config_.cqOnly && !cq) {
        dxStats_.record(DxClusterStats::NonCq, now);
        return;
    }
    if (!recentSpots_.accept(call, hz, cq, now)) {
        dxStats_.record(DxClusterStats::Duplicate, now);
        return;
    }
    const auto stamp = wxDateTime::Now();
    const auto utc = stamp.Format("%H%M", wxDateTime::UTC).ToStdString() + "Z";
    const char* role = cq ? "CQ" : (de ? "DE" : "");
    std::ostringstream comment;
    comment.imbue(std::locale::classic());
    comment << std::setw(4) << snr << " dB" << std::setw(4) << wpm << " WPM";
    if (*role) comment << "  " << role;

    std::ostringstream out;
    out.imbue(std::locale::classic());
    // Legacy clients read the frequency, callsign, comment, and UTC by column.
    const auto header = "DX de " + identity_.callsign + "-#:";
    const int frequencyWidth = std::max(0, 24 - static_cast<int>(header.size()));
    out << header << std::right << std::setw(frequencyWidth) << std::fixed << std::setprecision(1) << hz / 1000.0
        << "  " << std::left << std::setw(12) << call
        << ' ' << std::setw(30) << comment.str() << ' ' << utc << "\r\n";
    std::ostringstream history;
    history.imbue(std::locale::classic());
    history << std::right << std::setw(8) << std::fixed << std::setprecision(1) << hz / 1000.0
            << "  " << std::left << std::setw(11) << call << ' ' << historyDate(stamp)
            << ' ' << utc << ' ' << comment.str() << "\r\n";
    spotHistory_.push_back(history.str());
    if (spotHistory_.size() > DxClusterStats::historyLimit) spotHistory_.pop_front();
    dxStats_.record(cq ? DxClusterStats::Cq : DxClusterStats::Published, now);
    dxStats_.lastCall = call;
    dxStats_.lastHz = hz;
    dxStats_.lastUtc = utc;
    const auto line = out.str();
    for (auto& client : clients_) if (client.login == Login::Active && !client.closing && client.receiveSpots)
        queue(client, line);
}

void SkimmerNetwork::announceSelection(const std::string& call, std::int64_t hz) {
    if (!listener_ || hz <= 0 || !plausibleCall(call)) return;
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "To ALL de SKIMMER <" << timeZ("%H%M") << "Z> : Clicked on \"" << call
        << "\" at " << std::fixed << std::setprecision(1) << hz / 1000.0 << "\r\n";
    const auto line = out.str();
    for (auto& client : clients_) if (client.login == Login::Active && !client.closing)
        queue(client, line);
}

void SkimmerNetwork::spectrum(const Receiver::Spectrum& spectrum, ReceiverBand band,
                               std::int64_t origin, int direction) {
    const auto now = Clock::now();
    if (!udp_ || !origin || now < nextSpectrum_) return;
    nextSpectrum_ = now + std::chrono::milliseconds(333);
    const auto low = origin + direction * (direction > 0 ? band.low : band.high);
    const auto high = origin + direction * (direction > 0 ? band.high : band.low);
    if (low <= 0) return;
    constexpr std::size_t bins = 256;
    std::ostringstream packet;
    packet.imbue(std::locale::classic());
    packet << "<?xml version=\"1.0\" encoding=\"utf-8\"?><Spectrum><app>Morse Skimmer</app><Name>"
           << xmlText(config_.spectrumName) << "</Name><LowScopeFrequency>" << std::fixed
           << std::setprecision(3) << low / 1000.0 << "</LowScopeFrequency><HighScopeFrequency>"
           << high / 1000.0 << "</HighScopeFrequency><ScalingFactor>0.5</ScalingFactor><DataCount>"
           << bins << "</DataCount><SpectrumData>";
    for (std::size_t i = 0; i < bins; ++i) {
        const auto index = (direction > 0 ? i : bins - i - 1) * (spectrum.size() - 1) / (bins - 1);
        if (i) packet << ',';
        packet << std::lround(std::clamp(spectrum[index], 0.0f, 1.0f) * 130);
    }
    packet << "</SpectrumData></Spectrum>";
    const auto data = packet.str();
    udp_->SendTo(destination_, data.data(), data.size());
}
