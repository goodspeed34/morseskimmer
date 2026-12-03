// SPDX-License-Identifier: GPL-3.0-or-later
// Build with MSVC and shared MFC so the SDR Console DLL can attach to an MFC application.
#include <afxwin.h>
#include <string>

namespace {
CWinApp application;
HMODULE repeater = nullptr;
std::wstring repeaterPath;
using IqCallback = void (CALLBACK*)(const void*, int, int);
using RadioCallback = void (CALLBACK*)(const wchar_t*, long long, unsigned);
using SetIq = void (*)(IqCallback);
using SetRadio = void (*)(RadioCallback);
using Disconnect = void (*)();
SetIq setIq = nullptr;
SetRadio setRadio = nullptr;
Disconnect disconnect = nullptr;
bool connected = false;

template<class Function>
Function symbol(const char* name) {
    return reinterpret_cast<Function>(GetProcAddress(repeater, name));
}
}

extern "C" __declspec(dllexport) int openSdrConsoleRepeater(
    const wchar_t* path, const wchar_t* host, unsigned short port, unsigned short listener,
    HWND parent, IqCallback iq, RadioCallback radio) {
    AFX_MANAGE_STATE(AfxGetStaticModuleState());
    if (connected) return 0;
    if (repeater && repeaterPath != path) {
        AfxFreeLibrary(repeater);
        repeater = nullptr;
    }
    if (!repeater) {
        repeater = AfxLoadLibraryEx(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!repeater && GetLastError() == ERROR_INVALID_PARAMETER)
            repeater = AfxLoadLibraryEx(path, nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!repeater) {
            const auto error = GetLastError();
            return -static_cast<int>(error ? error : ERROR_MOD_NOT_FOUND);
        }
        repeaterPath = path;
    }
    const auto connect = symbol<BOOL (*)(CWnd*, const wchar_t*, WORD, WORD)>("SDRRepeaterConnect");
    const auto setProgram = symbol<void (*)(const wchar_t*)>("SDRRepeaterSetProgram");
    setIq = symbol<SetIq>("SDRRepeaterIQDataSetCallback");
    setRadio = symbol<SetRadio>("SDRRepeaterRadioSetCallback");
    disconnect = symbol<Disconnect>("SDRRepeaterDisconnect");
    // The modern export has an MFC parent and separate TCP and UDP ports.
    if (!symbol<FARPROC>("SDRRepeaterConnectUDPPort") || !connect || !setProgram ||
        !setIq || !setRadio || !disconnect) {
        AfxFreeLibrary(repeater);
        repeater = nullptr;
        return -ERROR_PROC_NOT_FOUND;
    }
    setProgram(L"Morse Skimmer");
    setIq(iq);
    setRadio(radio);
    connected = connect(CWnd::FromHandle(parent ? parent : GetDesktopWindow()), host, port, listener) != FALSE;
    if (!connected) {
        disconnect();
        setIq(nullptr);
        setRadio(nullptr);
    }
    return connected;
}

extern "C" __declspec(dllexport) void closeSdrConsoleRepeater() {
    AFX_MANAGE_STATE(AfxGetStaticModuleState());
    if (!connected) return;
    disconnect();
    setIq(nullptr);
    setRadio(nullptr);
    connected = false;
}
