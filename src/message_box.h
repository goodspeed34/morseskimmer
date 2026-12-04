// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <wx/defs.h>
#include <wx/intl.h>
#include <wx/strconv.h>

#include <exception>

inline wxString exceptionMessage(const std::exception& error) {
    auto message = wxString::FromUTF8(error.what());
    if (message.empty()) message = wxString(error.what(), wxConvLocal);
    message.Trim().Trim(false);
    return message.empty() ? _("The operation failed. No error details were available.") : wxGetTranslation(message);
}

// The message dialog icon to use in place of the one requested.
//
// A GTK message dialog asks the icon theme for a status icon, and the themes
// ship those as SVG. The AppImage bundles no SVG decoder -- carrying one also
// means carrying librsvg, libxml2 and a 9 MB ICU data table, which together
// came to a third of the package -- so in that build GTK cannot draw the icon
// and falls back to a broken-image placeholder. Asking for wxICON_NONE, which
// wxICON_MASK lists as a selection of its own, draws no icon there instead.
//
// Every other platform, Windows included, keeps the stock icon. MS_APPIMAGE is
// set by the appimage build option; see packaging/appimage.Dockerfile.
#ifdef MS_APPIMAGE
constexpr int messageIcon(int) { return wxICON_NONE; }
#else
constexpr int messageIcon(int icon) { return icon; }
#endif
