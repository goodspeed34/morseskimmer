// SPDX-License-Identifier: GPL-3.0-or-later
#include "radio.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <winhttp.h>
#include <oleauto.h>

#include <wx/log.h>
#include <wx/mstream.h>
#include <wx/xml/xml.h>

#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
struct Socket {
    SOCKET handle;
    ~Socket() { if (handle != INVALID_SOCKET) closesocket(handle); }
};

struct HttpHandle {
    HINTERNET handle;
    ~HttpHandle() { if (handle) WinHttpCloseHandle(handle); }
};

void require(bool success, const char* message) {
    if (!success) throw std::runtime_error(message);
}

struct Winsock {
    Winsock() {
        WSADATA data{};
        require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "Winsock initialization failed.");
    }
    ~Winsock() { WSACleanup(); }
};

std::int64_t parseFrequency(const std::string& value) {
    char* end = nullptr;
    const double hz = std::strtod(value.c_str(), &end);
    require(end != value.c_str() && *end == '\0' && hz >= 1 && hz <= 100000000000.0,
            "The radio returned an invalid frequency.");
    return std::llround(hz);
}

bool connectSocket(SOCKET socket, const ADDRINFOW& address) {
    u_long nonblocking = 1;
    if (ioctlsocket(socket, FIONBIO, &nonblocking) != 0) return false;
    if (connect(socket, address.ai_addr, static_cast<int>(address.ai_addrlen)) != 0) {
        if (WSAGetLastError() != WSAEWOULDBLOCK) return false;
        fd_set ready;
        FD_ZERO(&ready);
        FD_SET(socket, &ready);
        timeval timeout{2, 0};
        if (select(0, nullptr, &ready, nullptr, &timeout) != 1) return false;
        int error = 0;
        int size = sizeof(error);
        if (getsockopt(socket, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) ||
            error) return false;
    }
    nonblocking = 0;
    return ioctlsocket(socket, FIONBIO, &nonblocking) == 0;
}

std::string rigctld(const RadioSettings& settings, const std::string& command) {
    const Winsock winsock;
    ADDRINFOW hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct Addresses {
        ADDRINFOW* head = nullptr;
        ~Addresses() { if (head) FreeAddrInfoW(head); }
    } addresses;
    require(GetAddrInfoW(settings.host.c_str(), std::to_wstring(settings.port).c_str(),
                         &hints, &addresses.head) == 0, "Could not resolve the rigctld host.");
    const ULONGLONG deadline = GetTickCount64() + 4000;
    for (auto* address = addresses.head; address && GetTickCount64() < deadline;
         address = address->ai_next) {
        Socket socket{::socket(address->ai_family, address->ai_socktype, address->ai_protocol)};
        if (socket.handle == INVALID_SOCKET || !connectSocket(socket.handle, *address)) continue;
        const DWORD timeout = 2000;
        const auto* bytes = reinterpret_cast<const char*>(&timeout);
        setsockopt(socket.handle, SOL_SOCKET, SO_RCVTIMEO, bytes, sizeof(timeout));
        setsockopt(socket.handle, SOL_SOCKET, SO_SNDTIMEO, bytes, sizeof(timeout));
        for (std::size_t offset = 0; offset < command.size();) {
            const int sent = send(socket.handle, command.data() + offset,
                                  static_cast<int>(command.size() - offset), 0);
            require(sent > 0, "Could not send the rigctld command.");
            offset += sent;
        }
        std::string result;
        char buffer[128];
        const ULONGLONG readDeadline = GetTickCount64() + 2000;
        while (result.size() < 256 && GetTickCount64() < readDeadline) {
            const int count = recv(socket.handle, buffer, sizeof(buffer), 0);
            require(count > 0, "No complete response from rigctld.");
            result.append(buffer, count);
            const auto newline = result.find('\n');
            if (newline != std::string::npos) {
                result.resize(newline);
                if (!result.empty() && result.back() == '\r') result.pop_back();
                return result;
            }
        }
        throw std::runtime_error("Invalid response from rigctld.");
    }
    throw std::runtime_error("Could not connect to rigctld.");
}

std::string flrig(const RadioSettings& settings, std::int64_t hz) {
    HttpHandle session{WinHttpOpen(L"Morse Skimmer", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    require(session.handle != nullptr, "WinHTTP initialization failed.");
    WinHttpSetTimeouts(session.handle, 2000, 2000, 2000, 2000);
    HttpHandle connection{WinHttpConnect(session.handle, settings.host.c_str(), settings.port, 0)};
    require(connection.handle != nullptr, "Could not open the FLrig endpoint.");
    HttpHandle request{WinHttpOpenRequest(connection.handle, L"POST", L"/RPC2", nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0)};
    require(request.handle != nullptr, "Could not create the FLrig request.");
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    std::string body = hz
        ? "<methodCall><methodName>rig.set_frequency</methodName><params><param><value><double>" +
              std::to_string(hz) + "</double></value></param></params></methodCall>"
        : "<methodCall><methodName>rig.get_vfo</methodName><params/></methodCall>";
    const auto size = static_cast<DWORD>(body.size());
    require(WinHttpSendRequest(request.handle, L"Content-Type: text/xml\r\n", DWORD(-1),
                               body.data(), size, size, 0) &&
            WinHttpReceiveResponse(request.handle, nullptr), "FLrig did not respond.");
    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    require(WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                               WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                               WINHTTP_NO_HEADER_INDEX) && status == 200, "FLrig returned an HTTP error.");
    std::string xml;
    char buffer[1024];
    const ULONGLONG deadline = GetTickCount64() + 2000;
    while (xml.size() < 16384 && GetTickCount64() < deadline) {
        DWORD count = 0;
        require(WinHttpReadData(request.handle, buffer, sizeof(buffer), &count) != FALSE,
                "Could not read the FLrig response.");
        if (!count) {
            require(xml.find("<methodResponse>") != std::string::npos &&
                    xml.find("</methodResponse>") != std::string::npos &&
                    xml.find("<fault>") == std::string::npos, "FLrig rejected the request.");
            return xml;
        }
        xml.append(buffer, count);
    }
    throw std::runtime_error("Incomplete FLrig response.");
}

struct AutomationValue {
    VARIANT value{};
    ~AutomationValue() { VariantClear(&value); }
};

void callOmniRig(IDispatch& object, const wchar_t* name, WORD flags, VARIANT* result,
                 VARIANT* argument = nullptr) {
    auto* member = const_cast<wchar_t*>(name);
    DISPID id = 0;
    require(SUCCEEDED(object.GetIDsOfNames(IID_NULL, &member, 1, LOCALE_USER_DEFAULT, &id)),
            "The OmniRig installation lacks the requested CAT operation.");
    DISPPARAMS args{argument, nullptr, argument ? 1u : 0u, 0};
    require(SUCCEEDED(object.Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, flags, &args,
                                    result, nullptr, nullptr)),
            "OmniRig could not complete the CAT operation.");
}

std::int64_t omniRig(const RadioSettings& settings, std::int64_t hz) {
    // OmniRig v1 Automation class from VE3NEA's published type library.
    static constexpr CLSID classId{0x0839e8c6, 0xed30, 0x4950,
                                  {0x80, 0x87, 0x96, 0x6f, 0x97, 0x0f, 0x0c, 0xae}};
    struct Apartment {
        Apartment() {
            require(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)),
                    "Could not initialize COM for OmniRig.");
        }
        ~Apartment() { CoUninitialize(); }
    } apartment;
    struct Dispatch {
        IDispatch* object = nullptr;
        ~Dispatch() { if (object) object->Release(); }
    } server;
    require(SUCCEEDED(CoCreateInstance(classId, nullptr, CLSCTX_LOCAL_SERVER, IID_IDispatch,
                                      reinterpret_cast<void**>(&server.object))),
            "Could not open OmniRig. Install and configure Afreet OmniRig first.");
    AutomationValue rig;
    callOmniRig(*server.object, settings.rig == 2 ? L"Rig2" : L"Rig1", DISPATCH_PROPERTYGET, &rig.value);
    require(rig.value.vt == VT_DISPATCH && rig.value.pdispVal, "The selected OmniRig slot is unavailable.");
    auto& object = *rig.value.pdispVal;
    AutomationValue status, statusNumber;
    callOmniRig(object, L"Status", DISPATCH_PROPERTYGET, &status.value);
    constexpr long online = 4;
    require(SUCCEEDED(VariantChangeType(&statusNumber.value, &status.value, 0, VT_I4)) &&
            statusNumber.value.lVal == online, "The selected OmniRig radio is offline.");
    if (hz) {
        require(hz <= (std::numeric_limits<LONG>::max)(), "OmniRig accepts frequencies up to 2147483647 Hz.");
        AutomationValue frequency;
        frequency.value.vt = VT_I4;
        frequency.value.lVal = static_cast<LONG>(hz);
        callOmniRig(object, L"SetSimplexMode", DISPATCH_METHOD, nullptr, &frequency.value);
        return hz;
    }
    AutomationValue frequency, number;
    callOmniRig(object, L"GetRxFrequency", DISPATCH_METHOD, &frequency.value);
    require(SUCCEEDED(VariantChangeType(&number.value, &frequency.value, 0, VT_I4)) &&
            number.value.lVal > 0, "OmniRig returned no receive frequency.");
    return number.value.lVal;
}
std::optional<std::int64_t> n1mmFrequency(const char* data, int size, int radioNumber) {
    const std::string_view xml(data, size);
    if (xml.find('\0') != xml.npos || xml.find("<!DOCTYPE") != xml.npos) return std::nullopt;
    wxMemoryInputStream input(data, size);
    wxXmlDocument packet;
    const wxLogNull quiet;
    if (!packet.Load(input)) return std::nullopt;
    const auto* radio = packet.GetRoot();
    if (!radio || radio->GetName() != "RadioInfo") return std::nullopt;

    const auto field = [radio](const char* name) {
        for (auto* node = radio->GetChildren(); node; node = node->GetNext()) {
            if (node->GetType() == wxXML_ELEMENT_NODE && node->GetName() == name)
                return node->GetNodeContent().Trim().Trim(false);
        }
        return wxString{};
    };
    if (field("app") != "N1MM" || field("RadioNr") != wxString::Format("%d", radioNumber)) return std::nullopt;
    if (field("IsConnected").CmpNoCase("False") == 0) return 0;
    const auto value = field("Freq").ToStdString();
    std::int64_t units = 0;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, units);
    if (parsed.ec != std::errc{} || parsed.ptr != end || units <= 0 || units > 10000000000LL)
        return std::nullopt;
    return units * 10; // RadioInfo expresses receive frequency in 10 Hz units.
}
} // namespace

struct N1mmRadio::Listener {
    const Winsock winsock;
    const Socket socket{::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)};
    int radio;
    std::int64_t hz = 0;
    std::chrono::steady_clock::time_point updated;

    explicit Listener(const RadioSettings& settings) : radio(settings.n1mmRadio) {
        require(socket.handle != INVALID_SOCKET, "Could not open the N1MM UDP listener.");
        const int enabled = 1;
        const auto* option = reinterpret_cast<const char*>(&enabled);
        // Use the same sharing options as other N1MM broadcast consumers.
        require(setsockopt(socket.handle, SOL_SOCKET, SO_REUSEADDR, option, sizeof(enabled)) == 0 &&
                setsockopt(socket.handle, SOL_SOCKET, SO_BROADCAST, option, sizeof(enabled)) == 0,
                "Could not configure the N1MM UDP listener.");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(settings.n1mmPort);
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(socket.handle, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR)
            throw std::runtime_error("Could not bind the N1MM UDP listener. Check the listen port in CAT settings.");
        u_long nonblocking = 1;
        require(ioctlsocket(socket.handle, FIONBIO, &nonblocking) == 0,
                "Could not configure the N1MM UDP listener.");
    }
};

N1mmRadio::N1mmRadio(const RadioSettings& settings) : listener_(std::make_unique<Listener>(settings)) {}
N1mmRadio::~N1mmRadio() = default;

std::int64_t N1mmRadio::poll(std::chrono::steady_clock::time_point now) {
    auto& listener = *listener_;
    // Bound the work per UI tick, even when other traffic uses this port.
    for (int i = 0; i < 32; ++i) {
        char packet[4096];
        auto size = recv(listener.socket.handle, packet, sizeof(packet), 0);
        if (size == SOCKET_ERROR) {
            const auto error = WSAGetLastError();
            if (error == WSAEWOULDBLOCK) break;
            if (error == WSAEMSGSIZE) continue;
            throw std::runtime_error("Could not receive N1MM UDP broadcasts.");
        }
        while (size > 0 && packet[size - 1] == '\0') --size;
        if (const auto hz = n1mmFrequency(packet, size, listener.radio)) {
            listener.hz = *hz;
            listener.updated = now;
        }
    }
    // N1MM normally refreshes RadioInfo at least every 10 seconds.
    return now - listener.updated < std::chrono::seconds(25) ? listener.hz : 0;
}

std::int64_t radioFrequency(const RadioSettings& settings, std::int64_t hz) {
    if (settings.backend == RadioBackend::Rigctld) {
        if (!hz) return parseFrequency(rigctld(settings, "f\n"));
        require(rigctld(settings, "F " + std::to_string(hz) + "\n") == "RPRT 0",
                "rigctld rejected the frequency.");
        return hz;
    }
    if (settings.backend == RadioBackend::Flrig) {
        const auto xml = flrig(settings, hz);
        if (hz) return hz;
        const auto open = xml.find("<value>");
        require(open != std::string::npos, "FLrig returned no frequency.");
        const auto close = xml.find("</value>", open);
        require(close != std::string::npos, "FLrig returned an incomplete frequency.");
        auto value = xml.substr(open + 7, close - open - 7);
        if (!value.empty() && value.front() == '<') {
            const auto type = value.find('>');
            const auto end = value.find("</");
            require(type != std::string::npos && end != std::string::npos && type < end,
                    "FLrig returned an invalid value.");
            value = value.substr(type + 1, end - type - 1);
        }
        return parseFrequency(value);
    }
    if (settings.backend == RadioBackend::OmniRig) return omniRig(settings, hz);
    if (radioReadOnly(settings.backend)) throw std::runtime_error("N1MM UDP Broadcast is read-only.");
    throw std::runtime_error("Select a radio backend in Settings first.");
}
