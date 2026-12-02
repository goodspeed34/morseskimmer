// SPDX-License-Identifier: GPL-3.0-or-later
#include "radio.h"
#include "receiver.h"
#include "resource.h"
#include "version.h"

#include <commctrl.h>
#include <shlobj.h>
#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cwchar>
#include <future>
#include <stdexcept>

namespace {
enum Command {
    Start = 1000, Exit, Settings, Scope, Channels, OnTop, Tune, ReadDial, Blind,
    About, DataFolder, Clear, Callsigns
};
constexpr int history = 256;
constexpr UINT_PTR updateTimer = 1;
constexpr DWORD background = RGB(14, 23, 34);
constexpr DWORD ink = RGB(204, 221, 233);
constexpr DWORD accent = RGB(100, 212, 255);

struct State {
    HWND window{}, start{}, status{}, list{}, text{};
    HFONT font{};
    Receiver receiver;
    ReceiverMode mode = ReceiverMode::Audio;
    RadioSettings radio;
    UINT device = WAVE_MAPPER;
    std::wstring folder, ini, message = L"Audio stopped";
    bool scope = true, channelsVisible = true, top = false, blind = false, callsigns = false;
    std::int64_t dial = 0;
    std::future<std::int64_t> request;
    bool tuning = false;
    RECT waterfall{};
    RECT scopeArea{};
    BITMAPINFO bitmap{};
    std::array<std::uint32_t, history * history> pixels{};
    std::vector<Channel> rows;
    std::uint64_t selected = 0;
    bool updating = false;
};

void showError(HWND window, const char* message) {
    MessageBoxA(window, message, "Morse Skimmer", MB_OK | MB_ICONWARNING);
}

void loadSettings(State& app) {
    wchar_t folder[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, folder)))
        return;
    app.folder = std::wstring(folder) + L"\\Morse Skimmer";
    if (!CreateDirectoryW(app.folder.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
        return;
    app.ini = app.folder + L"\\settings.ini";
    const auto path = app.ini.c_str();
    if (GetPrivateProfileIntW(L"Receiver", L"Mode", 0, path) == 1)
        app.mode = ReceiverMode::SoftRock;
    const auto backend = GetPrivateProfileIntW(L"Radio", L"Backend", 0, path);
    if (backend <= static_cast<UINT>(RadioBackend::OmniRig))
        app.radio.backend = static_cast<RadioBackend>(backend);
    const auto port = GetPrivateProfileIntW(L"Radio", L"Port", 4532, path);
    if (port && port <= 65535) app.radio.port = static_cast<unsigned short>(port);
    app.radio.rig = GetPrivateProfileIntW(L"Radio", L"Rig", 1, path) == 2 ? 2 : 1;
    wchar_t host[256]{};
    GetPrivateProfileStringW(L"Radio", L"Host", L"127.0.0.1", host, 256, path);
    app.radio.host = host;
}

bool saveSettings(const State& app) {
    const auto path = app.ini.c_str();
    return !app.ini.empty() &&
        WritePrivateProfileStringW(L"Receiver", L"Mode", app.mode == ReceiverMode::SoftRock ? L"1" : L"0", path) &&
        WritePrivateProfileStringW(L"Radio", L"Backend",
            std::to_wstring(static_cast<int>(app.radio.backend)).c_str(), path) &&
        WritePrivateProfileStringW(L"Radio", L"Host", app.radio.host.c_str(), path) &&
        WritePrivateProfileStringW(L"Radio", L"Port", std::to_wstring(app.radio.port).c_str(), path) &&
        WritePrivateProfileStringW(L"Radio", L"Rig", std::to_wstring(app.radio.rig).c_str(), path);
}

void updateStatus(State& app) {
    SetWindowTextW(app.start, app.receiver.running() ? L"Stop Audio" : L"Start Audio");
    const auto dial = app.dial ? L"Dial " + std::to_wstring(app.dial) + L" Hz" : L"Dial unavailable";
    const auto status = app.message + L"     |     Channels " + std::to_wstring(app.rows.size()) +
                        L" / " + std::to_wstring(decoderCapacity) + L"     |     " + dial;
    SendMessageW(app.status, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(status.c_str()));
    const auto menu = GetMenu(app.window);
    CheckMenuItem(menu, Start, MF_BYCOMMAND | (app.receiver.running() ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, Scope, MF_BYCOMMAND | (app.scope ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, Channels, MF_BYCOMMAND | (app.channelsVisible ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, OnTop, MF_BYCOMMAND | (app.top ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, Blind, MF_BYCOMMAND | (app.blind ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu, Callsigns, MF_BYCOMMAND | (app.callsigns ? MF_CHECKED : MF_UNCHECKED));
}

void setSelection(State& app) {
    const auto selected = ListView_GetNextItem(app.list, -1, LVNI_SELECTED);
    if (selected < 0 || static_cast<std::size_t>(selected) >= app.rows.size()) {
        app.selected = 0;
        SetWindowTextW(app.text, L"");
        return;
    }
    const auto& row = app.rows[selected];
    app.selected = row.id;
    SetWindowTextW(app.text, row.text.c_str());
    SendMessageW(app.text, EM_SETSEL, row.text.size(), row.text.size());
    SendMessageW(app.text, EM_SCROLLCARET, 0, 0);
}

void refreshChannels(State& app, std::vector<Channel> rows, bool force = false) {
    if (!force && rows.size() == app.rows.size() &&
        std::equal(rows.begin(), rows.end(), app.rows.begin(), [](const Channel& a, const Channel& b) {
            return a.id == b.id && a.hz == b.hz && a.wpm == b.wpm && a.text == b.text &&
                   a.callsigns == b.callsigns;
        })) return;
    app.updating = true;
    SendMessageW(app.list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(app.list);
    app.rows = std::move(rows);
    int selected = -1;
    for (std::size_t i = 0; i < app.rows.size(); ++i) {
        const auto& row = app.rows[i];
        auto hz = std::to_wstring(row.hz);
        auto wpm = row.wpm > 0 ? std::to_wstring(row.wpm) : L"";
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = hz.data();
        ListView_InsertItem(app.list, &item);
        ListView_SetItemText(app.list, item.iItem, 1, wpm.data());
        const auto& cell = app.callsigns ? row.callsigns : row.text;
        ListView_SetItemText(app.list, item.iItem, 2, const_cast<wchar_t*>(cell.c_str()));
        if (row.id == app.selected) selected = item.iItem;
    }
    if (selected < 0 && !app.rows.empty()) selected = 0;
    if (selected >= 0) ListView_SetItemState(app.list, selected, LVIS_SELECTED, LVIS_SELECTED);
    SendMessageW(app.list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(app.list, nullptr, TRUE);
    app.updating = false;
    setSelection(app);
    updateStatus(app);
}

void addSpectrum(State& app) {
    const auto& values = app.receiver.spectrum();
    for (int y = 0; y < history; ++y) {
        auto* row = app.pixels.data() + y * history;
        std::move(row + 1, row + history, row);
        const float level = values[history - 1 - y];
        const auto red = static_cast<std::uint32_t>(14 + 210 * level * level * level);
        const auto green = static_cast<std::uint32_t>(23 + 202 * level);
        const auto blue = static_cast<std::uint32_t>(34 + 205 * std::sqrt(level));
        row[history - 1] = (red << 16) | (green << 8) | blue;
    }
}

void layout(State& app, int width, int height) {
    SendMessageW(app.status, WM_SIZE, 0, 0);
    RECT status{};
    GetWindowRect(app.status, &status);
    const int bottom = std::max(240, height - static_cast<int>(status.bottom - status.top));
    const int side = app.channelsVisible ? std::max(255, width / 3) : 0;
    const int graphRight = width - side - (side ? 19 : 11);
    const int scopeHeight = app.scope ? 96 : 0;
    const int transcriptHeight = 73;
    app.scopeArea = {10, 42, graphRight, 42 + scopeHeight};
    app.waterfall = {10, 49 + scopeHeight, graphRight - 55, bottom - 14 - transcriptHeight};
    MoveWindow(app.text, 10, bottom - transcriptHeight, width - 20, transcriptHeight - 9, TRUE);
    ShowWindow(app.list, app.channelsVisible ? SW_SHOW : SW_HIDE);
    if (app.channelsVisible) {
        MoveWindow(app.list, width - side - 10, 42, side, bottom - 55 - transcriptHeight, TRUE);
        ListView_SetColumnWidth(app.list, 2, side - 128);
    }
    InvalidateRect(app.window, nullptr, FALSE);
}

void paint(State& app) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(app.window, &ps);
    RECT client{};
    GetClientRect(app.window, &client);
    FillRect(dc, &client, GetSysColorBrush(COLOR_3DFACE));
    SelectObject(dc, app.font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
    SetTextAlign(dc, TA_LEFT | TA_BASELINE);
    const bool iq = app.mode == ReceiverMode::SoftRock;
    const auto caption = iq ? std::wstring(L"SOFTROCK I/Q  /  OFFSET Hz") : std::wstring(L"3 kHz RECEIVER  /  AUDIO Hz");
    TextOutW(dc, 11, 41, caption.c_str(), static_cast<int>(caption.size()));
    const auto rect = app.waterfall;
    if (app.channelsVisible) {
        RECT list{};
        GetWindowRect(app.list, &list);
        POINT origin{list.left, list.top};
        ScreenToClient(app.window, &origin);
        TextOutW(dc, origin.x, 41, L"DECODED CHANNELS", 16);
    }
    SetTextColor(dc, ink);
    HBRUSH brush = CreateSolidBrush(background);
    RECT graph = rect;
    graph.right += 55;
    FillRect(dc, &graph, brush);
    if (!app.blind && rect.bottom > rect.top) {
        StretchDIBits(dc, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                      0, 0, history, history, app.pixels.data(), &app.bitmap, DIB_RGB_COLORS, SRCCOPY);
    }
    const auto band = receiverBand(app.mode);
    for (int hz = iq ? band.low : band.tick; hz <= band.high; hz += band.tick) {
        const int y = rect.bottom - 3 - (hz - band.low) * (rect.bottom - rect.top - 15) / (band.high - band.low);
        const auto label = (iq && hz > 0 ? L"+" : L"") + std::to_wstring(hz);
        TextOutW(dc, rect.right + 7, y, label.c_str(), static_cast<int>(label.size()));
    }
    if (app.scope && !app.blind) {
        RECT plot = app.scopeArea;
        plot.top += 9;
        FillRect(dc, &plot, brush);
        const auto scopeLabel = L"BAND SCOPE  /  " + std::to_wstring(band.low) + L" to " +
                                std::to_wstring(band.high) + L" Hz";
        TextOutW(dc, plot.left + 10, plot.top + 17, scopeLabel.c_str(), static_cast<int>(scopeLabel.size()));
        const auto& spectrum = app.receiver.spectrum();
        const auto pen = CreatePen(PS_SOLID, 1, accent);
        const auto oldPen = SelectObject(dc, pen);
        for (std::size_t i = 0; i < spectrum.size(); ++i) {
            const int x = plot.left + 9 + static_cast<int>(i) * (plot.right - plot.left - 18) / (history - 1);
            const int y = plot.bottom - 8 - static_cast<int>(spectrum[i] * (plot.bottom - plot.top - 30));
            if (i) LineTo(dc, x, y);
            else MoveToEx(dc, x, y, nullptr);
        }
        SelectObject(dc, oldPen);
        DeleteObject(pen);
    }
    DeleteObject(brush);
    EndPaint(app.window, &ps);
}

std::wstring controlText(HWND dialog, int id) {
    wchar_t buffer[256]{};
    GetDlgItemTextW(dialog, id, buffer, 256);
    return buffer;
}

std::int64_t readNumber(HWND dialog, int id) {
    const auto input = controlText(dialog, id);
    wchar_t* end = nullptr;
    const auto value = std::wcstoll(input.c_str(), &end, 10);
    return input.empty() || *end ? 0 : value;
}

INT_PTR CALLBACK settingsDialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* app = reinterpret_cast<State*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (message == WM_INITDIALOG) {
        app = reinterpret_cast<State*>(lparam);
        SetWindowLongPtrW(dialog, DWLP_USER, lparam);
        auto add = [dialog](int id, const wchar_t* label) {
            SendDlgItemMessageW(dialog, id, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        };
        add(IDC_MODE, L"3 kHz Radio (mono)");
        add(IDC_MODE, L"SoftRock (stereo I/Q)");
        SendDlgItemMessageW(dialog, IDC_MODE, CB_SETCURSEL, static_cast<int>(app->mode), 0);
        add(IDC_INPUT, L"Windows default recording device");
        int selected = 0;
        for (UINT i = 0; i < waveInGetNumDevs(); ++i) {
            WAVEINCAPSW caps{};
            if (waveInGetDevCapsW(i, &caps, sizeof(caps)) != MMSYSERR_NOERROR) continue;
            const auto entry = SendDlgItemMessageW(dialog, IDC_INPUT, CB_ADDSTRING, 0,
                                                   reinterpret_cast<LPARAM>(caps.szPname));
            SendDlgItemMessageW(dialog, IDC_INPUT, CB_SETITEMDATA, entry, i);
            if (i == app->device) selected = static_cast<int>(entry);
        }
        SendDlgItemMessageW(dialog, IDC_INPUT, CB_SETCURSEL, selected, 0);
        for (auto backend : {L"None", L"Hamlib rigctld", L"FLrig", L"OmniRig CAT"})
            add(IDC_BACKEND, backend);
        SendDlgItemMessageW(dialog, IDC_BACKEND, CB_SETCURSEL, static_cast<int>(app->radio.backend), 0);
        SetDlgItemTextW(dialog, IDC_HOST, app->radio.host.c_str());
        SetDlgItemInt(dialog, IDC_PORT, app->radio.port, FALSE);
        add(IDC_RIG, L"Rig 1");
        add(IDC_RIG, L"Rig 2");
        SendDlgItemMessageW(dialog, IDC_RIG, CB_SETCURSEL, app->radio.rig - 1, 0);
        return TRUE;
    }
    if (message != WM_COMMAND || !app) return FALSE;
    const auto backend = SendDlgItemMessageW(dialog, IDC_BACKEND, CB_GETCURSEL, 0, 0);
    if (LOWORD(wparam) == IDC_BACKEND && HIWORD(wparam) == CBN_SELCHANGE) {
        if (backend == static_cast<int>(RadioBackend::Flrig) && GetDlgItemInt(dialog, IDC_PORT, nullptr, FALSE) == 4532)
            SetDlgItemInt(dialog, IDC_PORT, 12345, FALSE);
        if (backend == static_cast<int>(RadioBackend::Rigctld) && GetDlgItemInt(dialog, IDC_PORT, nullptr, FALSE) == 12345)
            SetDlgItemInt(dialog, IDC_PORT, 4532, FALSE);
        return TRUE;
    }
    if (LOWORD(wparam) == IDCANCEL) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (LOWORD(wparam) != IDOK) return FALSE;
    const auto port = readNumber(dialog, IDC_PORT);
    auto host = controlText(dialog, IDC_HOST);
    if ((backend == 1 || backend == 2) && (host.empty() || port < 1 || port > 65535)) {
        showError(dialog, "Enter a host and a TCP port between 1 and 65535.");
        return TRUE;
    }
    const auto device = SendDlgItemMessageW(dialog, IDC_INPUT, CB_GETCURSEL, 0, 0);
    app->device = device > 0
        ? static_cast<UINT>(SendDlgItemMessageW(dialog, IDC_INPUT, CB_GETITEMDATA, device, 0))
        : WAVE_MAPPER;
    app->mode = SendDlgItemMessageW(dialog, IDC_MODE, CB_GETCURSEL, 0, 0) == 1
        ? ReceiverMode::SoftRock : ReceiverMode::Audio;
    app->radio = {static_cast<RadioBackend>(backend), std::move(host),
                  static_cast<unsigned short>(port >= 1 && port <= 65535 ? port : 4532),
                  SendDlgItemMessageW(dialog, IDC_RIG, CB_GETCURSEL, 0, 0) == 1 ? 2 : 1};
    EndDialog(dialog, IDOK);
    return TRUE;
}

INT_PTR CALLBACK tuneDialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lparam);
        const auto hz = *reinterpret_cast<std::int64_t*>(lparam);
        if (hz) SetDlgItemTextW(dialog, IDC_FREQ, std::to_wstring(hz).c_str());
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    if (LOWORD(wparam) == IDCANCEL) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (LOWORD(wparam) != IDOK) return FALSE;
    const auto hz = readNumber(dialog, IDC_FREQ);
    if (hz < 1 || hz > 100000000000LL) {
        showError(dialog, "Enter a positive dial frequency in hertz (up to 100 GHz).");
        return TRUE;
    }
    *reinterpret_cast<std::int64_t*>(GetWindowLongPtrW(dialog, DWLP_USER)) = hz;
    EndDialog(dialog, IDOK);
    return TRUE;
}

void requestDial(State& app, std::int64_t hz) {
    if (app.request.valid()) return;
    if (app.radio.backend == RadioBackend::None) {
        showError(app.window, "Select a radio backend in Settings first.");
        return;
    }
    app.tuning = hz != 0;
    app.request = std::async(std::launch::async, radioFrequency, app.radio, hz);
    app.message = hz ? L"Tuning receiver…" : L"Reading dial…";
    updateStatus(app);
}

void stopAudio(State& app) {
    app.receiver.stop();
    app.message = L"Audio stopped";
}

void resetDisplay(State& app) {
    app.pixels.fill(0x000e1722);
    refreshChannels(app, {});
    wchar_t offset[] = L"Offset Hz";
    wchar_t audio[] = L"Audio Hz";
    LVCOLUMNW column{};
    column.mask = LVCF_TEXT;
    column.pszText = app.mode == ReceiverMode::SoftRock ? offset : audio;
    ListView_SetColumn(app.list, 0, &column);
}

void tick(State& app) {
    if (app.receiver.poll()) {
        if (!app.blind) {
            addSpectrum(app);
            InvalidateRect(app.window, &app.waterfall, FALSE);
            InvalidateRect(app.window, &app.scopeArea, FALSE);
        }
        refreshChannels(app, app.receiver.channels());
    }
    if (app.request.valid() &&
        app.request.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            app.dial = app.request.get();
            app.message = app.tuning ? L"Tune command accepted" : L"Dial frequency read";
        } catch (const std::exception& error) {
            app.message = L"Radio request failed";
            showError(app.window, error.what());
        }
        updateStatus(app);
    }
}

void command(State& app, int id) {
    const auto instance = GetModuleHandleW(nullptr);
    switch (id) {
    case Start:
        if (app.receiver.running()) stopAudio(app);
        else {
            app.receiver.start(app.device, app.mode);
            resetDisplay(app);
            app.message = L"Decoding receiver audio";
        }
        break;
    case Exit:
        DestroyWindow(app.window);
        return;
    case Settings: {
        if (app.request.valid()) {
            showError(app.window, "Wait for the radio request to finish.");
            break;
        }
        const auto device = app.device;
        const auto mode = app.mode;
        if (DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_SETTINGS), app.window, settingsDialog,
                            reinterpret_cast<LPARAM>(&app)) != IDOK) break;
        app.dial = 0;
        if (device != app.device || mode != app.mode) {
            resetDisplay(app);
            if (app.receiver.running()) {
                stopAudio(app);
                app.receiver.start(app.device, app.mode);
                app.message = L"Decoding receiver audio";
            }
        }
        if (!saveSettings(app)) showError(app.window, "Applied settings for this session. Could not write settings.ini.");
        break;
    }
    case Scope: app.scope = !app.scope; break;
    case Channels: app.channelsVisible = !app.channelsVisible; break;
    case Callsigns: {
        app.callsigns = !app.callsigns;
        app.channelsVisible = true;
        wchar_t decoded[] = L"Decode";
        wchar_t callsigns[] = L"Callsigns";
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT;
        column.pszText = app.callsigns ? callsigns : decoded;
        ListView_SetColumn(app.list, 2, &column);
        refreshChannels(app, app.rows, true);
        break;
    }
    case OnTop:
        app.top = !app.top;
        SetWindowPos(app.window, app.top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        break;
    case Blind: app.blind = !app.blind; break;
    case ReadDial: requestDial(app, 0); break;
    case Tune: {
        auto hz = app.dial;
        if (!app.request.valid() && DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_TUNE), app.window,
            tuneDialog, reinterpret_cast<LPARAM>(&hz)) == IDOK) {
            if (app.radio.backend != RadioBackend::OmniRig ||
                MessageBoxW(app.window, L"OmniRig will tune in simplex mode. Continue?",
                            L"Tune with OmniRig", MB_YESNO | MB_DEFBUTTON2) == IDYES)
                requestDial(app, hz);
        }
        break;
    }
    case Clear:
        if (app.receiver.running()) {
            app.receiver.stop();
            app.receiver.start(app.device, app.mode);
        }
        resetDisplay(app);
        break;
    case DataFolder:
        if (!app.folder.empty()) ShellExecuteW(app.window, L"open", app.folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case About:
        MessageBoxA(app.window, "Morse Skimmer " MS_VERSION "\n"
                    "Copyright (C) 2026 Gong BI1XJT <BI1XJT@rad1o.cn>\n"
                    "GPL-3.0-or-later. CW decoding by LibMorse.", "About Morse Skimmer",
                    MB_OK | MB_ICONINFORMATION);
        break;
    }
    updateStatus(app);
    RECT rect{};
    GetClientRect(app.window, &rect);
    layout(app, rect.right, rect.bottom);
}

void buildMenu(HWND window) {
    const auto bar = CreateMenu();
    auto menu = [bar](const wchar_t* name) {
        const auto panel = CreatePopupMenu();
        AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(panel), name);
        return panel;
    };
    auto file = menu(L"&File");
    AppendMenuW(file, MF_STRING, Start, L"Start / Stop Audio");
    AppendMenuW(file, MF_STRING, Exit, L"E&xit");
    auto view = menu(L"&View");
    AppendMenuW(view, MF_STRING, Channels, L"Decoded &Channels");
    AppendMenuW(view, MF_STRING, Callsigns, L"Callsign &List");
    AppendMenuW(view, MF_STRING, Scope, L"&Band Scope");
    AppendMenuW(view, MF_STRING, OnTop, L"Always on &Top");
    auto commands = menu(L"&Commands");
    AppendMenuW(commands, MF_STRING, ReadDial, L"&Read Dial Frequency");
    AppendMenuW(commands, MF_STRING, Tune, L"&Tune at…\tCtrl+F");
    AppendMenuW(commands, MF_STRING, Blind, L"&Blind Mode");
    AppendMenuW(commands, MF_STRING, Clear, L"&Reset Decode Session");
    AppendMenuW(commands, MF_STRING, Settings, L"&Settings…");
    auto help = menu(L"&Help");
    AppendMenuW(help, MF_STRING, DataFolder, L"&Data Folder");
    AppendMenuW(help, MF_STRING, About, L"&About Morse Skimmer");
    SetMenu(window, bar);
}

bool createChildren(State& app) {
    app.font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    auto control = [&](DWORD ex, const wchar_t* type, const wchar_t* title, DWORD style,
                       int id, int x = 0, int width = 0) {
        const auto handle = CreateWindowExW(ex, type, title, WS_CHILD | WS_VISIBLE | style,
            x, 5, width, 24, app.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
            GetModuleHandleW(nullptr), nullptr);
        if (handle) SendMessageW(handle, WM_SETFONT, reinterpret_cast<WPARAM>(app.font), TRUE);
        return handle;
    };
    app.start = control(0, L"BUTTON", L"Start Audio", BS_PUSHBUTTON, Start, 10, 88);
    const auto dial = control(0, L"BUTTON", L"Read Dial", BS_PUSHBUTTON, ReadDial, 104, 77);
    const auto tune = control(0, L"BUTTON", L"Tune…", BS_PUSHBUTTON, Tune, 187, 73);
    const auto settings = control(0, L"BUTTON", L"Settings…", BS_PUSHBUTTON, Settings, 266, 86);
    app.status = control(0, STATUSCLASSNAMEW, L"", 0, 0);
    app.list = control(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0);
    app.text = control(WS_EX_CLIENTEDGE, L"EDIT", L"", ES_MULTILINE | ES_READONLY |
                       ES_AUTOVSCROLL | WS_VSCROLL, 0);
    if (!app.start || !dial || !tune || !settings || !app.status || !app.list || !app.text) return false;
    ListView_SetExtendedListViewStyle(app.list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    const wchar_t* titles[] = {app.mode == ReceiverMode::SoftRock ? L"Offset Hz" : L"Audio Hz", L"WPM", L"Decode"};
    for (int i = 0; i < 3; ++i) {
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT | LVCF_WIDTH;
        column.pszText = const_cast<wchar_t*>(titles[i]);
        column.cx = i == 0 ? 66 : 46;
        ListView_InsertColumn(app.list, i, &column);
    }
    return true;
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* app = reinterpret_cast<State*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        app = static_cast<State*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
        app->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    if (!app) return DefWindowProcW(window, message, wparam, lparam);
    try {
        switch (message) {
        case WM_CREATE:
            if (!createChildren(*app)) return -1;
            buildMenu(window);
            updateStatus(*app);
            if (!SetTimer(window, updateTimer, 35, nullptr)) return -1;
            return 0;
        case WM_SIZE:
            if (wparam != SIZE_MINIMIZED && app->status) layout(*app, LOWORD(lparam), HIWORD(lparam));
            return 0;
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO*>(lparam)->ptMinTrackSize = {665, 400};
            return 0;
        case WM_PAINT: paint(*app); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_TIMER: tick(*app); return 0;
        case WM_COMMAND: command(*app, LOWORD(wparam)); return 0;
        case WM_NOTIFY: {
            const auto* notification = reinterpret_cast<NMHDR*>(lparam);
            if (!app->updating && notification->hwndFrom == app->list &&
                notification->code == LVN_ITEMCHANGED) setSelection(*app);
            return 0;
        }
        case WM_DESTROY:
            KillTimer(window, updateTimer);
            app->receiver.stop();
            PostQuitMessage(0);
            return 0;
        }
    } catch (const std::exception& error) {
        if (message == WM_TIMER || !app->receiver.running()) stopAudio(*app);
        updateStatus(*app);
        showError(window, error.what());
        return message == WM_CREATE ? -1 : 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&controls);
    WNDCLASSW cls{};
    cls.lpfnWndProc = windowProc;
    cls.hInstance = instance;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = L"MorseSkimmerMain";
    if (!RegisterClassW(&cls)) return 1;
    State app{};
    loadSettings(app);
    app.pixels.fill(0x000e1722);
    app.bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    app.bitmap.bmiHeader.biWidth = history;
    app.bitmap.bmiHeader.biHeight = -history;
    app.bitmap.bmiHeader.biPlanes = 1;
    app.bitmap.bmiHeader.biBitCount = 32;
    const auto window = CreateWindowExW(0, cls.lpszClassName, L"Morse Skimmer",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 940, 585,
        nullptr, nullptr, instance, &app);
    if (!window) return 1;
    ShowWindow(window, show);
    UpdateWindow(window);
    ACCEL key{FVIRTKEY | FCONTROL, 'F', Tune};
    const auto accelerator = CreateAcceleratorTableW(&key, 1);
    MSG message{};
    BOOL result;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (accelerator && TranslateAcceleratorW(window, accelerator, &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (accelerator) DestroyAcceleratorTable(accelerator);
    return result < 0 ? 1 : static_cast<int>(message.wParam);
}
