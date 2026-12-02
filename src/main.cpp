// SPDX-License-Identifier: GPL-3.0-or-later
#include "display.h"
#include "radio.h"
#include "receiver.h"
#include "resource.h"
#include "version.h"

#include <commctrl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cwchar>
#include <future>
#include <stdexcept>

namespace {
enum Command {
    Start = 1000, Exit, Settings, Scope, Channels, OnTop, Tune, ReadDial, Blind,
    About, DataFolder, Clear, Callsigns, Waterfall
};
constexpr UINT_PTR updateTimer = 1;
constexpr int axisWidth = 60;
constexpr int paneGap = 10;
constexpr int graphTop = 67;

struct State {
    HWND window{}, toolbar{}, status{}, list{}, text{};
    HIMAGELIST icons{};
    HFONT font{}, headingFont{}, dialFont{}, textFont{};
    Receiver receiver;
    SignalDisplay display;
    WaterfallSettings appearance;
    ReceiverMode mode = ReceiverMode::Audio;
    RadioSettings radio;
    UINT device = WAVE_MAPPER;
    std::wstring folder, ini, message;
    bool scope = true, channelsVisible = true, top = false, blind = false, callsigns = false;
    std::int64_t dial = 0;
    std::future<std::int64_t> request;
    bool tuning = false;
    RECT waterfall{};
    RECT scopeArea{};
    RECT dialArea{};
    RECT channelArea{};
    RECT transcriptArea{};
    std::vector<Channel> rows;
    std::uint64_t selected = 0;
    std::wstring transcript;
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
    app.device = GetPrivateProfileIntW(L"Receiver", L"Device", WAVE_MAPPER, path);
    if (app.device >= waveInGetNumDevs()) app.device = WAVE_MAPPER;
    const auto slider = [path](const wchar_t* key) {
        return static_cast<int>(std::min(100u, GetPrivateProfileIntW(L"Waterfall", key, 50, path)));
    };
    app.appearance = {slider(L"Brightness"), slider(L"Contrast"), slider(L"Gamma"),
                      GetPrivateProfileIntW(L"Waterfall", L"Color", 1, path) != 0};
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
        WritePrivateProfileStringW(L"Receiver", L"Device", std::to_wstring(app.device).c_str(), path) &&
        WritePrivateProfileStringW(L"Radio", L"Backend",
            std::to_wstring(static_cast<int>(app.radio.backend)).c_str(), path) &&
        WritePrivateProfileStringW(L"Radio", L"Host", app.radio.host.c_str(), path) &&
        WritePrivateProfileStringW(L"Radio", L"Port", std::to_wstring(app.radio.port).c_str(), path) &&
        WritePrivateProfileStringW(L"Radio", L"Rig", std::to_wstring(app.radio.rig).c_str(), path);
}

bool saveWaterfall(const State& app) {
    if (app.ini.empty()) return false;
    const auto write = [&app](const wchar_t* key, int value) {
        return WritePrivateProfileStringW(L"Waterfall", key, std::to_wstring(value).c_str(),
                                          app.ini.c_str()) != FALSE;
    };
    return write(L"Brightness", app.appearance.brightness) && write(L"Contrast", app.appearance.contrast) &&
           write(L"Gamma", app.appearance.gamma) && write(L"Color", app.appearance.color);
}

const wchar_t* radioName(RadioBackend backend) {
    switch (backend) {
    case RadioBackend::Rigctld: return L"Hamlib rigctld";
    case RadioBackend::Flrig: return L"FLrig";
    case RadioBackend::OmniRig: return L"OmniRig";
    case RadioBackend::None: return L"CAT off";
    }
    return L"CAT off";
}

void updateStatus(State& app) {
    const auto running = app.receiver.running();
    const auto audio = running ? L"  Receiving" : L"  Receiver stopped";
    const auto channels = L"  Decoders " + std::to_wstring(app.rows.size()) + L" / " +
                          std::to_wstring(decoderCapacity);
    const auto radio = app.message.empty() ? L"  " + std::wstring(radioName(app.radio.backend))
                                           : L"  " + app.message;
    SendMessageW(app.status, SB_SETTEXTW, 0, reinterpret_cast<LPARAM>(audio));
    SendMessageW(app.status, SB_SETTEXTW, 1, reinterpret_cast<LPARAM>(channels.c_str()));
    SendMessageW(app.status, SB_SETTEXTW, 2, reinterpret_cast<LPARAM>(radio.c_str()));
    SendMessageW(app.toolbar, TB_CHANGEBITMAP, Start, running ? 1 : 0);
    SendMessageW(app.toolbar, TB_CHECKBUTTON, Scope, app.scope);
    SendMessageW(app.toolbar, TB_CHECKBUTTON, Callsigns, app.callsigns);
    SendMessageW(app.toolbar, TB_CHECKBUTTON, Blind, app.blind);
    SendMessageW(app.toolbar, TB_ENABLEBUTTON, ReadDial, !app.request.valid());
    SendMessageW(app.toolbar, TB_ENABLEBUTTON, Tune, !app.request.valid());
    InvalidateRect(app.window, &app.dialArea, FALSE);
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
    LVITEMW item{};
    item.mask = LVIF_PARAM;
    item.iItem = selected;
    RECT caption = app.transcriptArea;
    caption.bottom = caption.top;
    caption.top -= 19;
    InvalidateRect(app.window, &caption, FALSE);
    if (selected < 0 || !ListView_GetItem(app.list, &item) ||
        static_cast<std::size_t>(item.lParam) >= app.rows.size()) {
        app.selected = 0;
        if (!app.transcript.empty()) {
            app.transcript.clear();
            SetWindowTextW(app.text, L"");
        }
        InvalidateRect(app.window, &app.waterfall, FALSE);
        InvalidateRect(app.window, &app.scopeArea, FALSE);
        return;
    }
    const auto& row = app.rows[item.lParam];
    const bool sameChannel = app.selected == row.id;
    app.selected = row.id;
    if (!sameChannel || app.transcript != row.text) {
        DWORD start = 0, end = 0;
        if (sameChannel)
            SendMessageW(app.text, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
        app.transcript = row.text;
        SetWindowTextW(app.text, app.transcript.c_str());
        if (sameChannel && (start != end || (GetFocus() == app.text && end < app.transcript.size())))
            SendMessageW(app.text, EM_SETSEL, start, end);
        else
            SendMessageW(app.text, EM_SETSEL, app.transcript.size(), app.transcript.size());
        SendMessageW(app.text, EM_SCROLLCARET, 0, 0);
    }
    InvalidateRect(app.window, &app.waterfall, FALSE);
    InvalidateRect(app.window, &app.scopeArea, FALSE);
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
    int first = -1;
    for (std::size_t i = 0; i < app.rows.size(); ++i) {
        const auto& row = app.rows[i];
        if (app.callsigns && row.callsigns.empty()) continue;
        auto hz = std::to_wstring(row.hz);
        auto wpm = row.wpm > 0 ? std::to_wstring(row.wpm) : L"";
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = hz.data();
        item.mask |= LVIF_PARAM;
        item.lParam = static_cast<LPARAM>(i);
        const int index = ListView_InsertItem(app.list, &item);
        if (index < 0) continue;
        if (first < 0) first = index;
        ListView_SetItemText(app.list, index, 1, wpm.data());
        auto cell = app.callsigns || row.text.size() <= 42
            ? (app.callsigns ? row.callsigns : row.text)
            : L"…" + row.text.substr(row.text.size() - 41);
        ListView_SetItemText(app.list, index, 2, cell.data());
        if (row.id == app.selected) selected = index;
    }
    if (selected < 0) selected = first;
    if (selected >= 0)
        ListView_SetItemState(app.list, selected, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    SendMessageW(app.list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(app.list, nullptr, TRUE);
    app.updating = false;
    setSelection(app);
    updateStatus(app);
}

void layout(State& app, int width, int height) {
    SendMessageW(app.status, WM_SIZE, 0, 0);
    RECT status{};
    GetWindowRect(app.status, &status);
    const int bottom = height - static_cast<int>(status.bottom - status.top);
    const int parts[] = {151, 294, -1};
    SendMessageW(app.status, SB_SETPARTS, 3, reinterpret_cast<LPARAM>(parts));
    updateStatus(app);

    MoveWindow(app.toolbar, 8, 5, width - 193, 32, TRUE);
    app.dialArea = {width - 177, 5, width - paneGap, 37};

    const int side = app.channelsVisible ? std::clamp(width / 3, 205, 372) : 0;
    const int graphRight = width - paneGap - (side ? side + paneGap : 0);
    const int transcriptTop = bottom - 87;
    const int graphBottom = transcriptTop - 27;
    const int scopeHeight = app.scope ? std::clamp((graphBottom - graphTop) / 3, 68, 112) : 0;
    const int waterBottom = graphBottom - (scopeHeight ? scopeHeight + 24 : 0);
    app.waterfall = {paneGap, graphTop, graphRight - axisWidth, waterBottom};
    app.scopeArea = {paneGap, graphBottom - scopeHeight, graphRight, graphBottom};
    app.channelArea = {graphRight + paneGap, graphTop, width - paneGap, graphBottom};
    app.transcriptArea = {paneGap, transcriptTop, width - paneGap, bottom - 9};

    MoveWindow(app.text, app.transcriptArea.left, app.transcriptArea.top,
               app.transcriptArea.right - app.transcriptArea.left,
               app.transcriptArea.bottom - app.transcriptArea.top, TRUE);
    ShowWindow(app.list, app.channelsVisible ? SW_SHOW : SW_HIDE);
    if (app.channelsVisible) {
        MoveWindow(app.list, app.channelArea.left, app.channelArea.top, side,
                   app.channelArea.bottom - app.channelArea.top, TRUE);
        ListView_SetColumnWidth(app.list, 2, side - 120);
    }
    InvalidateRect(app.window, nullptr, FALSE);
}

void fill(HDC dc, RECT rect, COLORREF color) {
    const auto brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

class PaintBuffer {
public:
    PaintBuffer(HDC screen, RECT client, RECT dirty) : screen_(screen), dirty_(dirty) {
        dc_ = CreateCompatibleDC(screen_);
        if (!dc_) return;
        bitmap_ = CreateCompatibleBitmap(screen_, client.right, client.bottom);
        if (bitmap_) {
            previous_ = SelectObject(dc_, bitmap_);
            IntersectClipRect(dc_, dirty.left, dirty.top, dirty.right, dirty.bottom);
        }
    }
    ~PaintBuffer() {
        if (previous_) {
            BitBlt(screen_, dirty_.left, dirty_.top, dirty_.right - dirty_.left, dirty_.bottom - dirty_.top,
                   dc_, dirty_.left, dirty_.top, SRCCOPY);
            SelectObject(dc_, previous_);
        }
        if (bitmap_) DeleteObject(bitmap_);
        if (dc_) DeleteDC(dc_);
    }
    HDC dc() const { return previous_ ? dc_ : screen_; }
private:
    HDC screen_, dc_{};
    RECT dirty_;
    HBITMAP bitmap_{};
    HGDIOBJ previous_{};
};

std::wstring dialLabel(std::int64_t hz) {
    if (!hz) return L"\u2014 kHz";
    auto fraction = std::to_wstring(1000 + hz % 1000);
    return std::to_wstring(hz / 1000) + L"." + fraction.substr(1) + L" kHz";
}

void paintContent(State& app, HDC dc, RECT client, RECT dirty) {
    fill(dc, dirty, RGB(235, 240, 245));
    fill(dc, {0, 0, client.right, 43}, GetSysColor(COLOR_BTNFACE));
    fill(dc, {0, 42, client.right, 43}, RGB(200, 211, 224));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(42, 61, 79));
    const auto originalFont = SelectObject(dc, app.headingFont);
    const auto caption = app.mode == ReceiverMode::SoftRock ? L"Waterfall  |  Offset Hz" : L"Waterfall  |  Audio Hz";
    TextOutW(dc, paneGap, graphTop - 19, caption, lstrlenW(caption));
    if (app.scope) TextOutW(dc, paneGap, app.scopeArea.top - 19, L"Band scope", 10);
    if (app.channelsVisible) {
        const auto header = app.callsigns ? L"Callsigns" : L"Decoded channels";
        TextOutW(dc, app.channelArea.left, graphTop - 19, header, lstrlenW(header));
    }

    std::optional<int> selected;
    const auto row = std::find_if(app.rows.begin(), app.rows.end(),
                                  [&](const auto& current) { return current.id == app.selected; });
    if (row != app.rows.end()) selected = row->hz;
    const auto title = selected ? L"Transcript  |  " + std::to_wstring(*selected) + L" Hz"
                                : L"Transcript";
    TextOutW(dc, paneGap, app.transcriptArea.top - 19, title.c_str(), static_cast<int>(title.size()));
    RECT graphBounds{app.waterfall.left, app.waterfall.top, app.scopeArea.right, app.scopeArea.bottom};
    RECT clip;
    if (IntersectRect(&clip, &graphBounds, &dirty))
        app.display.paint(dc, app.waterfall, app.scopeArea, receiverBand(app.mode),
                          app.receiver.spectrum(), app.receiver.running(), app.blind, selected);

    fill(dc, app.dialArea, RGB(21, 39, 53));
    SetTextColor(dc, RGB(171, 201, 212));
    SelectObject(dc, app.font);
    TextOutW(dc, app.dialArea.left + 8, app.dialArea.top + 3, L"RX DIAL", 7);
    SelectObject(dc, app.dialFont);
    SetTextColor(dc, RGB(120, 234, 209));
    RECT value = app.dialArea;
    value.left += 8;
    value.right -= 7;
    value.top += 8;
    const auto dial = dialLabel(app.dial);
    DrawTextW(dc, dial.c_str(), -1, &value, DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    SelectObject(dc, originalFont);
}

void paint(State& app) {
    PAINTSTRUCT ps{};
    const HDC dc = BeginPaint(app.window, &ps);
    RECT client{};
    GetClientRect(app.window, &client);
    if (!IsRectEmpty(&ps.rcPaint)) {
        PaintBuffer buffer(dc, client, ps.rcPaint);
        paintContent(app, buffer.dc(), client, ps.rcPaint);
    }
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

void updateRadioControls(HWND dialog, LRESULT backend) {
    const bool network = backend == static_cast<int>(RadioBackend::Rigctld) ||
                         backend == static_cast<int>(RadioBackend::Flrig);
    for (int id : {IDC_HOST_LABEL, IDC_HOST, IDC_PORT_LABEL, IDC_PORT})
        EnableWindow(GetDlgItem(dialog, id), network);
    for (int id : {IDC_RIG_LABEL, IDC_RIG})
        EnableWindow(GetDlgItem(dialog, id), backend == static_cast<int>(RadioBackend::OmniRig));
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
        updateRadioControls(dialog, static_cast<int>(app->radio.backend));
        return TRUE;
    }
    if (message != WM_COMMAND || !app) return FALSE;
    const auto backend = SendDlgItemMessageW(dialog, IDC_BACKEND, CB_GETCURSEL, 0, 0);
    if (LOWORD(wparam) == IDC_BACKEND && HIWORD(wparam) == CBN_SELCHANGE) {
        updateRadioControls(dialog, backend);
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

void setWaterfallControls(HWND dialog, WaterfallSettings settings) {
    for (const auto id : {IDC_BRIGHTNESS, IDC_CONTRAST, IDC_GAMMA}) {
        SendDlgItemMessageW(dialog, id, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
        SendDlgItemMessageW(dialog, id, TBM_SETTICFREQ, 25, 0);
        SendDlgItemMessageW(dialog, id, TBM_SETPAGESIZE, 0, 5);
    }
    SendDlgItemMessageW(dialog, IDC_BRIGHTNESS, TBM_SETPOS, TRUE, settings.brightness);
    SendDlgItemMessageW(dialog, IDC_CONTRAST, TBM_SETPOS, TRUE, settings.contrast);
    SendDlgItemMessageW(dialog, IDC_GAMMA, TBM_SETPOS, TRUE, settings.gamma);
    CheckDlgButton(dialog, IDC_COLOR, settings.color ? BST_CHECKED : BST_UNCHECKED);
}

void applyWaterfall(State& app, WaterfallSettings settings) {
    app.appearance = settings;
    app.display.configure(settings);
    InvalidateRect(app.window, &app.waterfall, FALSE);
}

INT_PTR CALLBACK waterfallDialog(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lparam);
        setWaterfallControls(dialog, reinterpret_cast<State*>(lparam)->appearance);
        return TRUE;
    }
    const auto id = LOWORD(wparam);
    if (message == WM_COMMAND && (id == IDOK || id == IDCANCEL)) {
        EndDialog(dialog, id);
        return TRUE;
    }
    if (message != WM_HSCROLL && (message != WM_COMMAND || (id != IDC_COLOR && id != IDC_DEFAULTS)))
        return FALSE;
    auto& app = *reinterpret_cast<State*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (message == WM_COMMAND && id == IDC_DEFAULTS) setWaterfallControls(dialog, {});
    const auto slider = [dialog](int control) {
        return static_cast<int>(SendDlgItemMessageW(dialog, control, TBM_GETPOS, 0, 0));
    };
    applyWaterfall(app, {slider(IDC_BRIGHTNESS), slider(IDC_CONTRAST), slider(IDC_GAMMA),
                         IsDlgButtonChecked(dialog, IDC_COLOR) == BST_CHECKED});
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
        if (MessageBoxW(app.window, L"Open Radio and Audio Settings to enable CAT control?",
                        L"CAT control is off", MB_YESNO | MB_ICONQUESTION) == IDYES)
            PostMessageW(app.window, WM_COMMAND, Settings, 0);
        return;
    }
    app.tuning = hz != 0;
    app.request = std::async(std::launch::async, radioFrequency, app.radio, hz);
    app.message = hz ? L"Tuning receiver…" : L"Reading dial…";
    updateStatus(app);
}

void stopAudio(State& app) {
    app.receiver.stop();
}

void resetDisplay(State& app) {
    app.display.clear();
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
            app.display.append(app.receiver.spectrum());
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
        app.message.clear();
        if (!saveSettings(app)) showError(app.window, "Applied settings for this session. Could not write settings.ini.");
        if (device != app.device || mode != app.mode) {
            resetDisplay(app);
            if (app.receiver.running()) {
                stopAudio(app);
                app.receiver.start(app.device, app.mode);
            }
        }
        break;
    }
    case Waterfall: {
        const auto original = app.appearance;
        const auto result = DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_WATERFALL), app.window,
                                            waterfallDialog, reinterpret_cast<LPARAM>(&app));
        if (result != IDOK) applyWaterfall(app, original);
        else if (!saveWaterfall(app)) showError(app.window, "Could not save waterfall settings.");
        break;
    }
    case Scope: app.scope = !app.scope; break;
    case Channels: app.channelsVisible = !app.channelsVisible; break;
    case Callsigns: {
        app.callsigns = !app.callsigns;
        app.channelsVisible = true;
        wchar_t decoded[] = L"Latest text";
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
        if (app.radio.backend == RadioBackend::None) {
            requestDial(app, 0);
            break;
        }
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
        app.receiver.reset();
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
    default:
        return;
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
    AppendMenuW(file, MF_STRING, Start, L"Start / Stop &Receiver\tF2");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file, MF_STRING, Exit, L"E&xit");
    auto view = menu(L"&View");
    AppendMenuW(view, MF_STRING, Channels, L"Decoded &Channels");
    AppendMenuW(view, MF_STRING, Callsigns, L"Callsign &List\tF4");
    AppendMenuW(view, MF_STRING, Scope, L"&Band Scope\tF3");
    AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(view, MF_STRING, Waterfall, L"&Waterfall Settings…");
    AppendMenuW(view, MF_STRING, Settings, L"&Radio and Audio Settings…");
    AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(view, MF_STRING, OnTop, L"Always on &Top");
    auto commands = menu(L"&Commands");
    AppendMenuW(commands, MF_STRING, ReadDial, L"&Read Dial Frequency");
    AppendMenuW(commands, MF_STRING, Tune, L"&Tune at…\tCtrl+F");
    AppendMenuW(commands, MF_STRING, Blind, L"&Blind Mode");
    AppendMenuW(commands, MF_STRING, Clear, L"&Reset Decode Session");
    auto help = menu(L"&Help");
    AppendMenuW(help, MF_STRING, DataFolder, L"&Data Folder");
    AppendMenuW(help, MF_STRING, About, L"&About Morse Skimmer");
    SetMenu(window, bar);
}

struct ToolbarAction {
    int command;
    int image;
    BYTE style;
    const wchar_t* text;
};

constexpr ToolbarAction actions[] = {
    {Start, 0, BTNS_AUTOSIZE | BTNS_SHOWTEXT, L"Receiver"},
    {0, 0, BTNS_SEP, L""},
    {Scope, 2, BTNS_CHECK, L"Band scope (F3)"},
    {Callsigns, 3, BTNS_CHECK, L"Callsign list (F4)"},
    {Blind, 4, BTNS_CHECK, L"Blind mode"},
    {Waterfall, 5, BTNS_BUTTON, L"Waterfall settings"},
    {0, 0, BTNS_SEP, L""},
    {Settings, 6, BTNS_BUTTON, L"Radio and audio settings"},
    {ReadDial, 7, BTNS_BUTTON, L"Read dial frequency"},
    {Tune, 8, BTNS_BUTTON, L"Tune at frequency (Ctrl+F)"},
    {0, 0, BTNS_SEP, L""},
    {Clear, 9, BTNS_BUTTON, L"Reset decode session"},
};

const wchar_t* toolbarHint(const State& app, UINT_PTR command) {
    if (command == Start) return app.receiver.running() ? L"Stop receiver (F2)" : L"Start receiver (F2)";
    for (const auto& action : actions)
        if (action.command && static_cast<UINT_PTR>(action.command) == command) return action.text;
    return L"";
}

bool populateToolbar(State& app) {
    constexpr int imageSize = 20;
    constexpr int icons[] = {IDI_START, IDI_STOP, IDI_SCOPE, IDI_CALLS, IDI_BLIND, IDI_WATERFALL,
                             IDI_RADIO, IDI_READ, IDI_TUNE, IDI_CLEAR};
    app.icons = ImageList_Create(imageSize, imageSize, ILC_COLOR32 | ILC_MASK, 10, 0);
    if (!app.icons) return false;
    for (const auto id : icons) {
        const auto image = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(id),
                                                        IMAGE_ICON, imageSize, imageSize, LR_DEFAULTCOLOR));
        if (!image) return false;
        const int index = ImageList_AddIcon(app.icons, image);
        DestroyIcon(image);
        if (index < 0) return false;
    }
    SendMessageW(app.toolbar, TB_BUTTONSTRUCTSIZE, sizeof(TBBUTTON), 0);
    SendMessageW(app.toolbar, TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_MIXEDBUTTONS | TBSTYLE_EX_DOUBLEBUFFER);
    SendMessageW(app.toolbar, TB_SETIMAGELIST, 0, reinterpret_cast<LPARAM>(app.icons));
    SendMessageW(app.toolbar, TB_SETBITMAPSIZE, 0, MAKELPARAM(imageSize, imageSize));
    SendMessageW(app.toolbar, TB_SETBUTTONSIZE, 0, MAKELPARAM(32, 30));
    std::array<TBBUTTON, std::size(actions)> buttons{};
    for (std::size_t i = 0; i < buttons.size(); ++i) {
        const auto& action = actions[i];
        auto& button = buttons[i];
        button.iBitmap = action.command ? action.image : 8;
        button.idCommand = action.command;
        button.fsState = TBSTATE_ENABLED;
        button.fsStyle = action.style;
        if (!action.command) continue;
        std::wstring label(action.text);
        label.push_back(L'\0');
        button.iString = SendMessageW(app.toolbar, TB_ADDSTRINGW, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }
    return SendMessageW(app.toolbar, TB_ADDBUTTONSW, buttons.size(), reinterpret_cast<LPARAM>(buttons.data())) != 0;
}

bool createChildren(State& app) {
    auto font = [](int size, int weight, const wchar_t* family) {
        return CreateFontW(-size, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, family);
    };
    app.font = font(13, FW_NORMAL, L"Segoe UI");
    app.headingFont = font(13, FW_SEMIBOLD, L"Segoe UI");
    app.dialFont = font(17, FW_SEMIBOLD, L"Consolas");
    app.textFont = font(15, FW_NORMAL, L"Consolas");
    auto control = [&](DWORD ex, const wchar_t* type, const wchar_t* title, DWORD style,
                       int id, int x = 0, int width = 0) {
        const auto handle = CreateWindowExW(ex, type, title, WS_CHILD | WS_VISIBLE | style,
            x, 5, width, 24, app.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
            GetModuleHandleW(nullptr), nullptr);
        if (handle) SendMessageW(handle, WM_SETFONT, reinterpret_cast<WPARAM>(app.font), TRUE);
        return handle;
    };
    app.toolbar = control(0, TOOLBARCLASSNAMEW, L"Receiver controls", TBSTYLE_FLAT | TBSTYLE_LIST |
                          TBSTYLE_TOOLTIPS | CCS_NOPARENTALIGN | CCS_NORESIZE | CCS_NODIVIDER, 300);
    app.status = control(0, STATUSCLASSNAMEW, L"", SBARS_SIZEGRIP, 301);
    app.list = control(0, WC_LISTVIEWW, L"Decoded channels", WS_BORDER | WS_TABSTOP | LVS_REPORT |
                       LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER, 302);
    app.text = control(0, L"EDIT", L"", WS_BORDER | WS_TABSTOP | ES_MULTILINE | ES_READONLY |
                       ES_AUTOVSCROLL | WS_VSCROLL, 303);
    if (!app.toolbar || !app.status || !app.list || !app.text || !populateToolbar(app)) return false;
    SendMessageW(app.text, WM_SETFONT, reinterpret_cast<WPARAM>(app.textFont), TRUE);
    SendMessageW(app.text, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(7, 7));
    ListView_SetExtendedListViewStyle(app.list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    const wchar_t* titles[] = {app.mode == ReceiverMode::SoftRock ? L"Offset Hz" : L"Audio Hz", L"WPM", L"Latest text"};
    for (int i = 0; i < 3; ++i) {
        LVCOLUMNW column{};
        column.mask = LVCF_TEXT | LVCF_WIDTH;
        column.pszText = const_cast<wchar_t*>(titles[i]);
        column.cx = i == 0 ? 66 : 46;
        ListView_InsertColumn(app.list, i, &column);
    }
    return true;
}

void pickChannel(State& app, POINT where) {
    if (PtInRect(&app.dialArea, where)) {
        requestDial(app, 0);
        return;
    }
    if (app.blind || !app.channelsVisible || !PtInRect(&app.waterfall, where)) return;
    const auto band = receiverBand(app.mode);
    const auto center = frequencyAtY(app.waterfall, band, where.y);
    int bestDistance = std::abs(center - frequencyAtY(app.waterfall, band, where.y + 14));
    int best = -1;
    for (int i = 0; i < ListView_GetItemCount(app.list); ++i) {
        LVITEMW item{};
        item.iItem = i;
        item.mask = LVIF_PARAM;
        if (!ListView_GetItem(app.list, &item)) continue;
        const int distance = std::abs(center - app.rows[item.lParam].hz);
        if (distance > bestDistance) continue;
        best = i;
        bestDistance = distance;
    }
    if (best >= 0) {
        ListView_SetItemState(app.list, best, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(app.list, best, FALSE);
    }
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
            reinterpret_cast<MINMAXINFO*>(lparam)->ptMinTrackSize = {680, 430};
            return 0;
        case WM_PAINT: paint(*app); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_TIMER: tick(*app); return 0;
        case WM_COMMAND: command(*app, LOWORD(wparam)); return 0;
        case WM_LBUTTONDOWN: pickChannel(*app, {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}); return 0;
        case WM_SETCURSOR: {
            if (LOWORD(lparam) != HTCLIENT) break;
            POINT where{};
            if (!GetCursorPos(&where) || !ScreenToClient(window, &where)) break;
            if (PtInRect(&app->dialArea, where)) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            if (app->channelsVisible && !app->blind && !app->rows.empty() &&
                PtInRect(&app->waterfall, where)) {
                SetCursor(LoadCursorW(nullptr, IDC_CROSS));
                return TRUE;
            }
            break;
        }
        case WM_NOTIFY: {
            const auto* notification = reinterpret_cast<NMHDR*>(lparam);
            if (notification->code == TTN_GETDISPINFOW) {
                auto* tooltip = reinterpret_cast<NMTTDISPINFOW*>(lparam);
                lstrcpynW(tooltip->szText, toolbarHint(*app, notification->idFrom), std::size(tooltip->szText));
            }
            if (!app->updating && notification->hwndFrom == app->list &&
                notification->code == LVN_ITEMCHANGED) setSelection(*app);
            return 0;
        }
        case WM_DESTROY:
            KillTimer(window, updateTimer);
            app->receiver.stop();
            SendMessageW(app->toolbar, TB_SETIMAGELIST, 0, 0);
            if (app->icons) ImageList_Destroy(app->icons);
            for (auto font : {app->font, app->headingFont, app->dialFont, app->textFont})
                if (font) DeleteObject(font);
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

class GraphicsRuntime {
public:
    GraphicsRuntime() {
        Gdiplus::GdiplusStartupInput input;
        if (Gdiplus::GdiplusStartup(&token_, &input, nullptr) != Gdiplus::Ok) token_ = 0;
    }
    ~GraphicsRuntime() { if (token_) Gdiplus::GdiplusShutdown(token_); }
    explicit operator bool() const { return token_ != 0; }
private:
    ULONG_PTR token_{};
};
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    GraphicsRuntime graphics;
    if (!graphics) {
        showError(nullptr, "Could not initialize GDI+ for the signal displays.");
        return 1;
    }
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES};
    InitCommonControlsEx(&controls);
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = windowProc;
    cls.hInstance = instance;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
    cls.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                                LR_SHARED));
    cls.lpszClassName = L"MorseSkimmerMain";
    if (!RegisterClassExW(&cls)) return 1;
    State app{};
    loadSettings(app);
    app.display.configure(app.appearance);
    const auto window = CreateWindowExW(0, cls.lpszClassName, L"Morse Skimmer",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 890, 570,
        nullptr, nullptr, instance, &app);
    if (!window) return 1;
    ShowWindow(window, show);
    UpdateWindow(window);
    ACCEL keys[] = {{FVIRTKEY | FCONTROL, 'F', Tune}, {FVIRTKEY, VK_F2, Start},
                    {FVIRTKEY, VK_F3, Scope}, {FVIRTKEY, VK_F4, Callsigns}};
    const auto accelerator = CreateAcceleratorTableW(keys, std::size(keys));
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
