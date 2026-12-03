// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "settings.h"

#include <functional>

class wxConfigBase;
class wxTopLevelWindow;

AppSettings readAppSettings(const wxConfigBase& config);
void writeAppSettings(wxConfigBase& config, const AppSettings& settings);
void showAppSettings(wxTopLevelWindow& parent, const AppSettings& settings,
                     const std::function<void(AppSettings)>& apply,
                     const std::function<void()>& callsUpdated);
void setWindowTransitions(wxTopLevelWindow& window, bool disabled);
