// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>

#ifdef _WIN32
#include <chrono>
#include <memory>
#endif

enum class RadioBackend { None, Rigctld, Flrig, OmniRig, N1mm };

struct RadioSettings {
    RadioBackend backend = RadioBackend::None;
    std::wstring host = L"127.0.0.1";
    unsigned short port = 4532;
    int rig = 1;
    unsigned short n1mmPort = 12060;
    int n1mmRadio = 1;
};

constexpr bool radioReadOnly(RadioBackend backend) { return backend == RadioBackend::N1mm; }

// Zero reads the current dial frequency. A positive value tunes the receiver.
std::int64_t radioFrequency(const RadioSettings& settings, std::int64_t hz);

#ifdef _WIN32
class N1mmRadio {
public:
    explicit N1mmRadio(const RadioSettings& settings);
    ~N1mmRadio();
    std::int64_t poll(std::chrono::steady_clock::time_point now);

private:
    struct Listener;
    std::unique_ptr<Listener> listener_;
};
#endif
