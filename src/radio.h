// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>

enum class RadioBackend { None, Rigctld, Flrig, OmniRig };

struct RadioSettings {
    RadioBackend backend = RadioBackend::None;
    std::wstring host = L"127.0.0.1";
    unsigned short port = 4532;
    int rig = 1;
};

// Zero reads the current dial frequency. A positive value tunes the receiver.
std::int64_t radioFrequency(const RadioSettings& settings, std::int64_t hz);
