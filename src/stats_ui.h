// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "stats.h"

#include <wx/panel.h>

class wxStaticText;

class StatsPanel final : public wxPanel {
public:
    explicit StatsPanel(wxWindow* parent);
    void update(const SessionStats& stats, const DxClusterStats& dx);

private:
    class Page;
    struct Row {
        wxStaticText *left, *right;
        void set(const wxString& first, const wxString& second) const;
        void set(const PeakStat<std::size_t>& counts) const;
    };
    Row cpu_, ram_, telnet_, rate_, decoders_, cq_, calls_, snr_, speed_;
    Row users_, subscribers_, clusterRate_;
    std::array<Row, DxClusterStats::EventCount> activity_;
    wxStaticText *listener_, *history_, *cache_, *lastSpot_;
    wxStaticText* elapsed_;
};
