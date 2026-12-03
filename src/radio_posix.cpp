// SPDX-License-Identifier: GPL-3.0-or-later
#include "radio.h"

#include <curl/curl.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cmath>
#include <codecvt>
#include <cstdlib>
#include <locale>
#include <memory>
#include <stdexcept>

namespace {
using Clock = std::chrono::steady_clock;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::int64_t parseFrequency(std::string value) {
    const auto first = value.find_first_not_of(" \r\n\t");
    require(first != std::string::npos, "The radio returned no frequency.");
    value = value.substr(first, value.find_last_not_of(" \r\n\t") - first + 1);
    char* end = nullptr;
    const auto hz = std::strtod(value.c_str(), &end);
    require(end != value.c_str() && *end == '\0' && hz >= 1 && hz <= 100000000000.0,
            "The radio returned an invalid frequency.");
    return std::llround(hz);
}

bool waitFor(int fd, short events, Clock::time_point deadline) {
    while (Clock::now() < deadline) {
        const auto wait = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
        pollfd item{fd, events, 0};
        const int result = poll(&item, 1, static_cast<int>(wait.count()) + 1);
        if (result < 0 && errno == EINTR) continue;
        return result > 0 && (item.revents & events);
    }
    return false;
}

std::string rigctld(const std::string& host, unsigned short port, const std::string& command) {
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* first = nullptr;
    require(getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &first) == 0,
            "Could not resolve the rigctld host.");
    const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> addresses(first, freeaddrinfo);
    const auto deadline = Clock::now() + std::chrono::seconds(3);
    for (auto* address = first; address && Clock::now() < deadline; address = address->ai_next) {
        struct Socket { int fd; ~Socket() { if (fd >= 0) close(fd); } };
        const Socket client{socket(address->ai_family, address->ai_socktype, address->ai_protocol)};
        const auto fd = client.fd;
        if (fd < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0) continue;
#ifdef SO_NOSIGPIPE
        const int suppress = 1;
        if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &suppress, sizeof(suppress)) < 0) continue;
#endif
        if (connect(fd, address->ai_addr, address->ai_addrlen) < 0) {
            if (errno != EINPROGRESS || !waitFor(fd, POLLOUT, deadline)) continue;
            int error = 0;
            socklen_t length = sizeof(error);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0 || error) continue;
        }
#ifdef MSG_NOSIGNAL
        constexpr int sendFlags = MSG_NOSIGNAL;
#else
        constexpr int sendFlags = 0;
#endif
        for (std::size_t written = 0; written < command.size();) {
            require(waitFor(fd, POLLOUT, deadline), "Sending the rigctld command timed out.");
            const auto count = send(fd, command.data() + written, command.size() - written, sendFlags);
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
            require(count > 0, "Could not send the rigctld command.");
            written += count;
        }
        std::string response;
        while (response.size() < 256) {
            require(waitFor(fd, POLLIN, deadline), "No complete response from rigctld.");
            char data[128];
            const auto count = recv(fd, data, sizeof(data), 0);
            if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
            require(count > 0, "No complete response from rigctld.");
            response.append(data, count);
            const auto newline = response.find('\n');
            if (newline != std::string::npos) {
                response.resize(newline);
                if (!response.empty() && response.back() == '\r') response.pop_back();
                return response;
            }
        }
        throw std::runtime_error("Invalid response from rigctld.");
    }
    throw std::runtime_error("Could not connect to rigctld.");
}

std::size_t receiveXml(char* data, std::size_t size, std::size_t count, void* context) noexcept {
    try {
        auto& response = *static_cast<std::string*>(context);
        const auto bytes = size * count;
        if (bytes > 16384 - response.size()) return 0;
        response.append(data, bytes);
        return bytes;
    } catch (...) {
        return 0;
    }
}

std::int64_t flrig(const std::string& host, unsigned short port, std::int64_t hz) {
    struct Runtime {
        Runtime() { require(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK, "Could not initialize HTTP."); }
        ~Runtime() { curl_global_cleanup(); }
    };
    static const Runtime runtime;
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
    require(curl != nullptr, "Could not initialize HTTP.");
    require(host.find_first_of("/@?# \t\r\n") == std::string::npos, "Invalid FLrig host.");
    const auto server = host.find(':') != std::string::npos && host.front() != '[' ? "[" + host + "]" : host;
    const auto url = "http://" + server + ":" + std::to_string(port) + "/RPC2";
    const std::string body = hz
        ? "<methodCall><methodName>rig.set_frequency</methodName><params><param><value><double>" +
              std::to_string(hz) + "</double></value></param></params></methodCall>"
        : "<methodCall><methodName>rig.get_vfo</methodName><params/></methodCall>";
    const std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
        curl_slist_append(nullptr, "Content-Type: text/xml"), curl_slist_free_all);
    require(headers != nullptr, "Could not create HTTP headers.");
    std::string xml;
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_PROXY, "");
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, receiveXml);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &xml);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, 3500L);
    curl_easy_setopt(curl.get(), CURLOPT_FAILONERROR, 1L);
    require(curl_easy_perform(curl.get()) == CURLE_OK, "FLrig did not return a successful HTTP response.");
    require(xml.find("<methodResponse>") != std::string::npos &&
            xml.find("</methodResponse>") != std::string::npos && xml.find("<fault>") == std::string::npos,
            "FLrig rejected the request.");
    if (hz) return hz;
    const auto first = xml.find("<value>");
    require(first != std::string::npos, "FLrig returned no frequency.");
    const auto end = xml.find("</value>", first);
    require(end != std::string::npos, "FLrig returned an incomplete frequency.");
    auto value = xml.substr(first + 7, end - first - 7);
    const auto tag = value.find_first_not_of(" \r\n\t");
    if (tag != std::string::npos && value[tag] == '<') {
        const auto start = value.find('>', tag);
        const auto close = value.find("</", tag);
        require(start != std::string::npos && close != std::string::npos && start < close,
                "FLrig returned an invalid value.");
        value = value.substr(start + 1, close - start - 1);
    }
    return parseFrequency(value);
}
}

std::int64_t radioFrequency(const RadioSettings& settings, std::int64_t hz) {
    const auto host = std::wstring_convert<std::codecvt_utf8<wchar_t>>{}.to_bytes(settings.host);
    require(!host.empty(), "Enter a CAT server host.");
    if (settings.backend == RadioBackend::Rigctld) {
        if (!hz) return parseFrequency(rigctld(host, settings.port, "f\n"));
        require(rigctld(host, settings.port, "F " + std::to_string(hz) + "\n") == "RPRT 0",
                "rigctld rejected the frequency.");
        return hz;
    }
    if (settings.backend == RadioBackend::Flrig) return flrig(host, settings.port, hz);
    throw std::runtime_error("Select rigctld or FLrig in Settings first.");
}
