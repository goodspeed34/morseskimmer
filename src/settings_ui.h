// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "settings.h"

#include <functional>

class wxConfigBase;
class wxString;
class wxTopLevelWindow;

AppSettings readAppSettings(const wxConfigBase& config);
void writeAppSettings(wxConfigBase& config, const AppSettings& settings);
void showAppSettings(wxTopLevelWindow& parent, const AppSettings& settings,
                     const wxString& scpFile,
                     const std::function<void(AppSettings)>& apply,
                     const std::function<void()>& callsUpdated,
                     const std::function<void(const RadioSettings&)>& prepareCatTest);
void setWindowTransitions(wxTopLevelWindow& window, bool disabled);
