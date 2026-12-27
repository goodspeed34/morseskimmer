// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "profiles.h"
#include <optional>

class wxWindow;
class wxMenu;

struct ProfileUI {
    ProfileStore& store;
    wxWindow* parent = nullptr;
    ProfileSession* active = nullptr;
    std::function<void()> renamed;
    std::function<bool()> prepareSwitch;
    std::function<void(ProfileSession)> switchTo;

    std::vector<Profile> displayed = {};

    void populate(wxMenu& menu);
    // At startup, reuse this process for the first selection.
    std::optional<ProfileSession> manage();
    std::optional<ProfileSession> startup(int argc, wxChar** argv);

private:
    enum class Action { New, Clone, Rename, Remove, Reset, Replace, Switch, Launch, Manage };
    wxString perform(wxWindow* window, Action action, Profile target = {});
};
