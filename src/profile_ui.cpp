// SPDX-License-Identifier: GPL-3.0-or-later
#include "profile_ui.h"
#include "message_box.h"
#include "receiver.h"

#include <wx/wx.h>
#include <wx/filename.h>
#include <wx/listctrl.h>
#include <wx/stdpaths.h>
#include <wx/wupdlock.h>

#include <algorithm>
#include <set>

namespace {
void report(wxWindow* window, const wxString& message) {
    wxMessageBox(message, _("Configurations"), wxOK | messageIcon(wxICON_WARNING), window);
}

bool confirm(wxWindow* window, const wxString& question) {
    return wxMessageBox(question, _("Configurations"),
                        wxYES_NO | wxNO_DEFAULT | messageIcon(wxICON_QUESTION), window) == wxYES;
}

void launch(ProfileStore& store, const Profile& p) {
    // Recheck the selection before spawning so stale rows appear in the batch
    // error report. The child takes its own long-lived lock by stable ID.
    store.open(p.id);
    auto executable = wxStandardPaths::Get().GetExecutablePath();
#ifdef MS_APPIMAGE
    // The parent's mounted AppDir may disappear as soon as it exits.
    wxString image;
    if (wxGetEnv("APPIMAGE", &image) && wxFileName::FileExists(image)) executable = image;
#endif
    const wxString option = "--profile-id=" + p.id;
    const auto path = executable.ToStdWstring(), arg = option.ToStdWstring();
    const wchar_t* const args[] = {path.c_str(), arg.c_str(), nullptr};
    if (wxExecute(args, wxEXEC_ASYNC | wxEXEC_MAKE_GROUP_LEADER) <= 0)
        throw std::runtime_error("Could not start a new instance.");
}

wxString receiverName(long mode) {
    switch (static_cast<ReceiverMode>(mode)) {
        case ReceiverMode::Audio: return _("3 kHz radio");
        case ReceiverMode::SdrIq: return _("SDR I/Q (IF)");
        case ReceiverMode::SdrConsole: return "SDRConsole V3";
        case ReceiverMode::TciAf: return "TCI AF";
        case ReceiverMode::TciIq: return "TCI IQ";
        case ReceiverMode::SpyServer: return "SpyServer";
        case ReceiverMode::SoapySdr: return "SoapySDR";
    }
    return "-";
}

wxString copyName(const Profile& source, const std::vector<Profile>& all) {
    for (unsigned i = 1;; ++i) {
        const auto suffix = i == 1 ? _(" - Copy") : wxString::Format(_(" - Copy %u"), i);
        auto name = source.label().Left(64 - suffix.length()) + suffix;
        if (std::none_of(all.begin(), all.end(), [&](const Profile& p) { return p.matches(name); }))
            return name;
    }
}
}

wxString ProfileUI::perform(wxWindow* window, Action action, Profile target) {
    const bool current = active && target.id == active->profile.id;
    try {
        switch (action) {
            case Action::Manage: manage(); break;
            case Action::Switch: {
                auto next = store.open(target.id);
                if (prepareSwitch()) switchTo(std::move(next));
                break;
            }
            case Action::Launch: launch(store, target); break;
            case Action::New:
            case Action::Rename:
            case Action::Clone: {
                const bool clone = action == Action::Clone, rename = action == Action::Rename;
                wxString initial;
                if (clone) initial = copyName(target, store.list());
                if (rename) initial = target.label();
                const auto prompt = clone ?
                    _("Receiver and CAT settings will be copied. Network outputs and Telnet\nwill be disabled and the password cleared.\n\nConfiguration name") :
                    _("Configuration name");
                wxTextEntryDialog dialog(window, prompt, clone ? _("Clone Configuration") :
                                         rename ? _("Rename Configuration") : _("New Configuration"), initial);
                dialog.SetMaxLength(64);
                while (dialog.ShowModal() == wxID_OK) {
                    try {
                        if (!rename) return store.create(dialog.GetValue(), target.id).id;
                        store.rename(target, dialog.GetValue(), active);
                        if (current) {
                            active->profile.name = target.name;
                            renamed();
                        }
                        return target.id;
                    } catch (const std::exception& e) { report(window, exceptionMessage(e)); }
                }
                break;
            }
            case Action::Remove:
                if (confirm(window, wxString::Format(_("Delete configuration \"%s\" and its settings?"), target.label())))
                    store.remove(target);
                break;
            case Action::Replace:
            case Action::Reset: {
                wxString source;
                if (action == Action::Replace) {
                    wxArrayString names, ids;
                    for (const auto& p : store.list()) {
                        if (p.id == target.id || !p.readable) continue;
                        names.Add(p.label());
                        ids.Add(p.id);
                    }
                    if (names.empty()) throw std::runtime_error("No other configuration is available.");
                    wxSingleChoiceDialog choice(window, _("Source configuration"), _("Clone Into Configuration"), names);
                    if (choice.ShowModal() != wxID_OK) break;
                    source = ids[choice.GetSelection()];
                    if (!confirm(window, wxString::Format(
                            _("Replace \"%s\" with settings from \"%s\"?\n\nNetwork outputs and Telnet will be disabled and the password cleared."),
                            target.label(), choice.GetStringSelection()))) break;
                } else if (!confirm(window, wxString::Format(_("Reset \"%s\" to factory settings?"), target.label()))) break;
                if (current && !prepareSwitch()) break;
                auto next = store.replace(target, source, active);
                if (current) switchTo(std::move(next));
                break;
            }
        }
    } catch (const std::exception& e) { report(window, exceptionMessage(e)); }
    return {};
}

void ProfileUI::populate(wxMenu& menu) {
    const auto all = store.list();
    if (std::equal(all.begin(), all.end(), displayed.begin(), displayed.end(),
                   [](const Profile& a, const Profile& b) {
                       return std::tie(a.id, a.name, a.busy, a.readable) == std::tie(b.id, b.name, b.busy, b.readable);
                   })) return;
    displayed = all;
    // Keep the two permanent commands and their handlers.
    while (menu.GetMenuItemCount() > 3) menu.Destroy(menu.FindItemByPosition(0));
    const bool initial = menu.GetMenuItemCount() == 0;
    size_t pos = 0;
    const auto add = [this, &menu](wxMenu& m, const wxString& text, Action action, const Profile& target, bool enabled = true) {
        auto* item = m.Append(wxID_ANY, text);
        item->Enable(enabled);
        m.Bind(wxEVT_MENU, [this, action, target, &menu](wxCommandEvent&) {
            perform(parent, action, target);
            // GTK has already sized a popup by the time MENU_OPEN arrives.
            // Refresh here as well, once the command's own submenu is closed.
            if (!parent->IsBeingDeleted()) parent->CallAfter([this, &menu] {
                try { populate(menu); }
                catch (const std::exception& e) { report(parent, exceptionMessage(e)); }
            });
        }, item->GetId());
    };
    for (const auto& p : all) {
        const bool current = p.id == active->profile.id;
        const bool editable = current || !p.busy;
        auto* sub = new wxMenu;
        auto name = p.label();
        name.Replace("&", "&&");
        if (!p.readable) name = wxString::Format(_("%s (unavailable)"), name);
        else if (current) name = wxString::FromUTF8("●  ") + name;
        else if (p.busy) name = wxString::Format(_("%s (running)"), name);
        menu.Insert(pos++, wxID_ANY, name, sub);
        add(*sub, _("&Switch To"), Action::Switch, p, !p.busy && p.readable);
        add(*sub, _("Open in &New Window"), Action::Launch, p, !p.busy && p.readable);
        sub->AppendSeparator();
        add(*sub, _("&Clone..."), Action::Clone, p, p.readable);
        add(*sub, _("Clone &From..."), Action::Replace, p, editable && all.size() > 1);
        add(*sub, _("&Rename..."), Action::Rename, p, editable);
        sub->AppendSeparator();
        add(*sub, _("Rese&t..."), Action::Reset, p, editable);
        add(*sub, _("&Delete..."), Action::Remove, p, !p.busy && p.id != "default");
    }
    if (!initial) return;
    menu.AppendSeparator();
    add(menu, _("&New Configuration..."), Action::New, {});
    add(menu, _("&Manage Configurations..."), Action::Manage, {});
}

std::optional<ProfileSession> ProfileUI::manage() {
    wxDialog dialog(parent, wxID_ANY, _("Configuration Manager"), wxDefaultPosition, wxDefaultSize,
                    wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
    auto* layout = new wxBoxSizer(wxVERTICAL);
    const int gap = dialog.FromDIP(10);
    auto* list = new wxListCtrl(&dialog, wxID_ANY, wxDefaultPosition, dialog.FromDIP(wxSize(610, 240)),
                                wxLC_REPORT | wxLC_HRULES);
    const bool checks = list->EnableCheckBoxes();
    for (const auto& column : {std::pair{_("Configuration"), 237}, std::pair{_("Receiver"), 145},
                               std::pair{_("Telnet"), 86}, std::pair{_("Status"), 112}})
        list->AppendColumn(column.first, wxLIST_FORMAT_LEFT, dialog.FromDIP(column.second));
    layout->Add(new wxStaticText(&dialog, wxID_ANY, _("Select one or more configurations to open in separate windows.")),
                0, wxALL, gap);
    layout->Add(list, 1, wxLEFT | wxRIGHT | wxEXPAND, gap);
    auto* tools = new wxBoxSizer(wxHORIZONTAL);
    auto button = [&](const wxString& title) {
        auto* b = new wxButton(&dialog, wxID_ANY, title);
        tools->Add(b, 0, wxRIGHT, gap / 2);
        return b;
    };
    auto* create = button(_("&New..."));
    auto* clone = button(_("&Clone..."));
    auto* rename = button(_("&Rename..."));
    auto* remove = button(_("&Delete..."));
    layout->Add(tools, 0, wxALL, gap);
    auto* buttons = new wxStdDialogButtonSizer;
    auto* open = new wxButton(&dialog, wxID_OK, _("Open &Selected"));
    auto* close = new wxButton(&dialog, wxID_CANCEL, _("Close"));
    buttons->AddButton(open);
    buttons->AddButton(close);
    buttons->Realize();
    layout->Add(buttons, 0, wxALL | wxEXPAND, gap);
    dialog.SetSizerAndFit(layout);
    dialog.SetMinSize(dialog.GetSize());
    open->SetDefault();
    dialog.CentreOnParent();

    std::vector<Profile> rows;
    std::optional<ProfileSession> first;
    auto current = [&](const Profile& p) { return active && active->profile.id == p.id; };
    auto selected = [&](long i) { return list->GetItemState(i, wxLIST_STATE_SELECTED) != 0; };
    auto single = [&]() -> const Profile* {
        const auto i = list->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
        return i >= 0 && i < static_cast<long>(rows.size()) && list->GetSelectedItemCount() == 1 ? &rows[i] : nullptr;
    };
    auto choices = [&] {
        std::vector<Profile> checked, highlighted;
        for (long i = 0; i < static_cast<long>(rows.size()); ++i) {
            if (rows[i].busy || !rows[i].readable) continue;
            if (checks && list->IsItemChecked(i)) checked.push_back(rows[i]);
            if (selected(i)) highlighted.push_back(rows[i]);
        }
        return checked.empty() ? highlighted : checked;
    };
    bool refreshing = false;
    auto update = [&] {
        if (refreshing) return;
        const auto* p = single();
        clone->Enable(p && p->readable);
        rename->Enable(p && (!p->busy || current(*p)));
        remove->Enable(p && !p->busy && p->id != "default");
        open->Enable(!choices().empty());
    };
    auto refresh = [&](const wxString& focus = {}) {
        auto all = store.list();
        const auto sameRow = [](const Profile& a, const Profile& b) {
            return std::tie(a.id, a.name, a.mode, a.busy, a.readable, a.telnet, a.port) ==
                   std::tie(b.id, b.name, b.mode, b.busy, b.readable, b.telnet, b.port);
        };
        if (focus.empty() && std::equal(rows.begin(), rows.end(), all.begin(), all.end(), sameRow)) return;
        std::set<wxString> marked, highlighted;
        for (long i = 0; i < static_cast<long>(rows.size()); ++i) {
            if (checks && list->IsItemChecked(i)) marked.insert(rows[i].id);
            if (selected(i)) highlighted.insert(rows[i].id);
        }
        wxWindowUpdateLocker freeze(list);
        refreshing = true;
        list->DeleteAllItems();
        rows = std::move(all);
        for (const auto& p : rows) {
            const auto i = list->InsertItem(list->GetItemCount(), p.label());
            list->SetItem(i, 1, p.readable ? receiverName(p.mode) : wxString{});
            list->SetItem(i, 2, p.telnet ? wxString::Format("%ld", p.port) : _("Off"));
            list->SetItem(i, 3, !p.readable ? _("Unavailable") : current(p) ? _("Current") : p.busy ? _("Running") : _("Available"));
            if (checks && !p.busy && p.readable && marked.count(p.id)) list->CheckItem(i, true);
            if (focus.empty() ? highlighted.count(p.id) != 0 : focus == p.id) {
                list->SetItemState(i, wxLIST_STATE_SELECTED, wxLIST_STATE_SELECTED);
                if (!focus.empty()) list->EnsureVisible(i);
            }
        }
        refreshing = false;
        update();
    };
    refresh();
    wxTimer timer(&dialog);
    dialog.Bind(wxEVT_TIMER, [&](wxTimerEvent&) {
        try { refresh(); }
        catch (const std::exception& e) { timer.Stop(); report(&dialog, exceptionMessage(e)); }
    }, timer.GetId());
    timer.Start(1000);
    for (auto item : {std::pair{create, Action::New}, std::pair{clone, Action::Clone},
                      std::pair{rename, Action::Rename}, std::pair{remove, Action::Remove}}) {
        item.first->Bind(wxEVT_BUTTON, [&, action = item.second](wxCommandEvent&) {
            timer.Stop();
            const auto* target = single();
            if (action == Action::New || target) {
                const auto focus = perform(&dialog, action, action == Action::New ? Profile{} : *target);
                try { refresh(focus); }
                catch (const std::exception& e) { report(&dialog, exceptionMessage(e)); }
            }
            timer.Start(1000);
        });
    }
    list->Bind(wxEVT_LIST_ITEM_SELECTED, [&](wxListEvent&) { update(); });
    list->Bind(wxEVT_LIST_ITEM_DESELECTED, [&](wxListEvent&) { update(); });
    list->Bind(wxEVT_LIST_ITEM_CHECKED, [&](wxListEvent& e) {
        const auto index = static_cast<size_t>(e.GetIndex());
        if (index < rows.size() && (rows[index].busy || !rows[index].readable))
            list->CheckItem(e.GetIndex(), false);
        update();
    });
    list->Bind(wxEVT_LIST_ITEM_UNCHECKED, [&](wxListEvent&) { update(); });
    auto start = [&](const std::vector<Profile>& items) {
        if (items.empty()) return;
        timer.Stop();
        wxString failures;
        bool launched = false;
        for (const auto& p : items) {
            try {
                if (!active && !first) first = store.open(p.id);
                else launch(store, p);
                launched = true;
            } catch (const std::exception& e) {
                failures += p.label() + wxS(" — ") + exceptionMessage(e) + "\n";
            }
        }
        if (!failures.empty()) report(&dialog, failures);
        if (launched) dialog.EndModal(wxID_OK);
        else timer.Start(1000);
    };
    open->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) { start(choices()); });
    list->Bind(wxEVT_LIST_ITEM_ACTIVATED, [&](wxListEvent& event) {
        const auto& p = rows.at(event.GetIndex());
        if (!p.busy && p.readable) start({p});
    });
    dialog.ShowModal();
    timer.Stop();
    return first;
}

std::optional<ProfileSession> ProfileUI::startup(int argc, wxChar** argv) {
    wxString name, id = "default";
    bool manager = false, explicitId = false;
    for (int i = 1; i < argc; ++i) {
        const wxString arg(argv[i]);
#ifdef __APPLE__
        if (arg.StartsWith("-psn_")) continue;
#endif
        if (manager || explicitId || !name.empty())
            throw std::runtime_error("Choose only one configuration at startup.");
        if (arg == "--profiles") manager = true;
        else if (arg.StartsWith("--profile-id=", &id)) explicitId = true;
        else if ((arg == "--config" || arg == "--profile" || arg == "-c") && i + 1 < argc)
            name = argv[++i];
        else if (!arg.StartsWith("--config=", &name) && !arg.StartsWith("--profile=", &name))
            throw std::runtime_error("Use --config NAME, -c NAME, --profile NAME or --profiles.");
        if (!manager && !explicitId && name.Trim().Trim(false).empty())
            throw std::runtime_error("Enter a configuration name.");
    }
    if (manager) return manage();
    if (!name.empty()) {
        const auto all = store.list();
        const auto it = std::find_if(all.begin(), all.end(), [&](const Profile& p) { return p.matches(name); });
        if (it != all.end()) id = it->id;
        else {
            if (!confirm(nullptr, wxString::Format(_("Create configuration \"%s\"?"), name))) return {};
            id = store.create(name).id;
        }
    }
    try { return store.open(id); }
    catch (const ProfileBusy&) {
        if (explicitId || !name.empty()) throw;
        return manage();
    }
}
