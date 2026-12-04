// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "desktop_audio.h"

struct SdrConsoleSettings {
    std::wstring host = L"127.0.0.1";
    unsigned short port = 50050;
    unsigned short listener = 50051;
    std::wstring dllPath;
};

std::wstring detectSdrConsoleRepeater();
std::unique_ptr<DesktopAudioCapture> openSdrConsole(const SdrConsoleSettings& settings);
