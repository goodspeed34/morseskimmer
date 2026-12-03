// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "cairo_display.h"

#include <wx/settings.h>
#include <wx/window.h>

inline CanvasColors canvasColors(const wxWindow& window) {
    const auto rgb = [](const wxColour& color) -> std::uint32_t {
        return (color.Red() << 16) | (color.Green() << 8) | color.Blue();
    };
    return {rgb(window.GetBackgroundColour()), rgb(window.GetForegroundColour()),
            rgb(wxSystemSettings::GetColour(wxSYS_COLOUR_HIGHLIGHT))};
}
