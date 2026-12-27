// SPDX-License-Identifier: GPL-3.0-or-later
#include "stats_ui.h"

#include <wx/intl.h>
#include <wx/notebook.h>
#include <wx/sizer.h>
#include <wx/statline.h>
#include <wx/stattext.h>

namespace {
void setValue(wxStaticText* field, const wxString& value) {
    if (field->GetLabel() != value) field->SetLabel(value);
}
}

class StatsPanel::Page final : public wxPanel {
public:
    explicit Page(wxNotebook* parent) : wxPanel(parent) {
        SetSizer(new wxBoxSizer(wxVERTICAL));
    }

    void section(const wxString& title, const wxString& first, const wxString& second) {
        grid_ = new wxFlexGridSizer(3, FromDIP(6), FromDIP(10));
        grid_->AddGrowableCol(0);
        const auto heading = [&](const wxString& label, bool numeric) {
            auto* field = new wxStaticText(this, wxID_ANY, label, wxDefaultPosition, wxDefaultSize,
                                           numeric ? wxALIGN_RIGHT : wxALIGN_LEFT);
            field->SetFont(field->GetFont().Bold());
            grid_->Add(field, 0, wxEXPAND);
        };
        heading(title, false);
        heading(first, true);
        heading(second, true);
        GetSizer()->Add(grid_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(12));
        GetSizer()->Add(new wxStaticLine(this), 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(10));
    }

    Row row(const wxString& label) {
        grid_->Add(new wxStaticText(this, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL);
        const auto value = [&] {
            auto* field = new wxStaticText(this, wxID_ANY, wxS("—"), wxDefaultPosition, wxSize(width_, -1),
                                           wxALIGN_RIGHT | wxST_NO_AUTORESIZE);
            grid_->Add(field, 0, wxEXPAND);
            return field;
        };
        return {value(), value()};
    }

    wxStaticText* detail(const wxString& label) {
        auto* line = new wxBoxSizer(wxHORIZONTAL);
        line->Add(new wxStaticText(this, wxID_ANY, label), 0, wxRIGHT, FromDIP(10));
        auto* field = new wxStaticText(this, wxID_ANY, wxS("—"), wxDefaultPosition, wxSize(2 * width_, -1),
                                       wxALIGN_RIGHT | wxST_NO_AUTORESIZE | wxST_ELLIPSIZE_MIDDLE);
        line->Add(field, 1);
        GetSizer()->Add(line, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(9));
        return field;
    }

private:
    // Reserve space for changing values so the columns never jump as numbers grow.
    const int width_ = GetTextExtent("99,999.9 MiB").x + FromDIP(6);
    wxFlexGridSizer* grid_ = nullptr;
};

StatsPanel::StatsPanel(wxWindow* parent) : wxPanel(parent) {
    auto* layout = new wxBoxSizer(wxVERTICAL);
    auto* book = new wxNotebook(this, wxID_ANY);
    auto* overview = new Page(book);
    overview->section(_("Morse Skimmer"), _("Current"), _("Peak"));
    cpu_ = overview->row(_("CPU"));
    ram_ = overview->row(_("RAM"));
    telnet_ = overview->row(_("Telnet users"));
    rate_ = overview->row(_("DX spots/min"));
    overview->section(_("Spectrum"), _("Current"), _("Peak"));
    decoders_ = overview->row(_("Decoders"));
    cq_ = overview->row(_("CQ stations"));
    calls_ = overview->row(_("Callsigns"));
    overview->section(_("Signals"), _("Min"), _("Max"));
    snr_ = overview->row(_("SNR"));
    speed_ = overview->row(_("CW speed"));
    book->AddPage(overview, _("Overview"));

    auto* cluster = new Page(book);
    listener_ = cluster->detail(_("Telnet server"));
    cluster->section(_("DX Cluster"), _("Current"), _("Peak"));
    users_ = cluster->row(_("Telnet users"));
    subscribers_ = cluster->row(_("Receiving spots"));
    clusterRate_ = cluster->row(_("DX spots/min"));
    cluster->section(_("Activity"), _("Last 60 s"), _("Session"));
    activity_[DxClusterStats::Published] = cluster->row(_("Published spots"));
    activity_[DxClusterStats::Cq] = cluster->row(_("CQ spots"));
    activity_[DxClusterStats::Duplicate] = cluster->row(_("Duplicates blocked"));
    activity_[DxClusterStats::NonCq] = cluster->row(_("Non-CQ filtered"));
    activity_[DxClusterStats::MissingInfo] = cluster->row(_("No call or frequency"));
    activity_[DxClusterStats::HistoryRequest] = cluster->row(_("SH/DX requests"));
    history_ = cluster->detail(_("SH/DX history"));
    cache_ = cluster->detail(_("5-minute cache"));
    lastSpot_ = cluster->detail(_("Last spot"));
    cluster->GetSizer()->AddSpacer(FromDIP(10));
    book->AddPage(cluster, _("DX Cluster"));
    layout->Add(book, 1, wxEXPAND | wxALL, FromDIP(6));

    auto* footer = new wxBoxSizer(wxHORIZONTAL);
    footer->Add(new wxStaticText(this, wxID_ANY, _("Session time")));
    footer->AddStretchSpacer();
    elapsed_ = new wxStaticText(this, wxID_ANY, "00:00:00", wxDefaultPosition, wxSize(FromDIP(100), -1),
                                wxALIGN_RIGHT | wxST_NO_AUTORESIZE);
    footer->Add(elapsed_);
    layout->Add(footer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
    SetSizerAndFit(layout);
}

void StatsPanel::Row::set(const wxString& first, const wxString& second) const {
    setValue(left, first);
    setValue(right, second);
}

void StatsPanel::Row::set(const PeakStat<std::size_t>& counts) const {
    set(wxString::Format("%zu", counts.current), wxString::Format("%zu", counts.peak));
}

void StatsPanel::update(const SessionStats& stats, const DxClusterStats& dx) {
    const auto format = [](const wxString& pattern, const auto& value) {
        return value ? wxString::Format(pattern, *value) : wxString(wxS("—"));
    };
    cpu_.set(format("%.1f%%", stats.cpuPercent.current), format("%.1f%%", stats.cpuPercent.peak));
    ram_.set(format("%.1f MiB", stats.ramMiB.current), format("%.1f MiB", stats.ramMiB.peak));
    telnet_.set(dx.users);
    rate_.set(dx.spotsPerMinute);
    decoders_.set(stats.decoders);
    cq_.set(stats.cqStations);
    calls_.set(stats.callsigns);
    snr_.set(format("%d dB", stats.snr.minimum), format("%d dB", stats.snr.maximum));
    speed_.set(format(_("%d WPM"), stats.speed.minimum), format(_("%d WPM"), stats.speed.maximum));

    setValue(listener_, dx.port ? wxString::Format(_("Port %d"), dx.port) + wxS(" · ") +
                                  (dx.cqOnly ? _("CQ only") : _("All spots")) : _("Off"));
    users_.set(dx.users);
    subscribers_.set(dx.subscribers);
    clusterRate_.set(dx.spotsPerMinute);
    for (std::size_t i = 0; i < activity_.size(); ++i) {
        const auto& counts = dx.counts(static_cast<DxClusterStats::Event>(i));
        activity_[i].set(wxString::Format("%zu", counts.minute), wxString::Format("%zu", counts.session));
    }
    setValue(history_, wxString::Format("%zu / %zu", dx.historySize, DxClusterStats::historyLimit));
    setValue(cache_, wxString::Format("%zu", dx.cacheSize));
    setValue(lastSpot_, dx.lastCall.empty() ? wxString(wxS("—")) :
             wxString::Format(wxS("%s   %.1f kHz   %s"), wxString::FromUTF8(dx.lastCall),
                              dx.lastHz / 1000.0, wxString::FromUTF8(dx.lastUtc)));
    const auto elapsed = std::chrono::steady_clock::now() - stats.started;
    const long long seconds = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
    setValue(elapsed_, wxString::Format("%02lld:%02lld:%02lld", seconds / 3600, seconds / 60 % 60, seconds % 60));
}
