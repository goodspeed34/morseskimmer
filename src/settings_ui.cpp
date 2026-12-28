// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings_ui.h"
#include "message_box.h"
#include "profiles.h"

#include <wx/wx.h>
#include <wx/confbase.h>
#include <wx/filepicker.h>
#include <wx/notebook.h>
#include <wx/progdlg.h>
#include <wx/scrolwin.h>
#include <wx/spinctrl.h>
#include <wx/wfstream.h>
#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>
#include <winhttp.h>
#else
#include <curl/curl.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <limits>
#include <map>
#include <stdexcept>
#include <thread>

namespace {
constexpr double maxSoapySdrPpm = 1000;
constexpr std::size_t maxScpBytes = 16 * 1024 * 1024;

std::int64_t testCatFrequency(const RadioSettings& radio) {
#ifdef _WIN32
    if (radio.backend == RadioBackend::N1mm) {
        using namespace std::chrono_literals;
        N1mmRadio listener(radio);
        const auto deadline = std::chrono::steady_clock::now() + 12s;
        do {
            if (const auto hz = listener.poll(std::chrono::steady_clock::now())) return hz;
            std::this_thread::sleep_for(50ms);
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error("No N1MM Radio broadcast with a receive frequency arrived. Check the listen port and radio number.");
    }
#endif
    return radioFrequency(radio, 0);
}

#ifdef _WIN32
struct HttpHandle {
    HINTERNET value = nullptr;
    ~HttpHandle() { if (value) WinHttpCloseHandle(value); }
};

std::string downloadScp() {
    HttpHandle session{WinHttpOpen(L"Morse Skimmer/0.3", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.value) throw std::runtime_error("Could not initialize HTTPS.");
    WinHttpSetTimeouts(session.value, 10000, 10000, 10000, 15000);
    HttpHandle connection{WinHttpConnect(session.value, L"www.supercheckpartial.com",
                                         INTERNET_DEFAULT_HTTPS_PORT, 0)};
    if (!connection.value) throw std::runtime_error("Could not connect to Super Check Partial.");
    HttpHandle request{WinHttpOpenRequest(connection.value, L"GET", L"/MASTER.SCP", nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)};
    if (!request.value || !WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                              WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.value, nullptr))
        throw std::runtime_error("Could not download the Super Check Partial file.");
    DWORD status = 0, statusSize = sizeof(status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX) ||
        status != 200)
        throw std::runtime_error("Super Check Partial returned an unsuccessful HTTP response.");
    std::string data;
    char buffer[16384];
    for (;;) {
        DWORD count = 0;
        if (!WinHttpReadData(request.value, buffer, sizeof(buffer), &count))
            throw std::runtime_error("The Super Check Partial download was interrupted.");
        if (!count) break;
        if (data.size() + count > maxScpBytes) throw std::runtime_error("The downloaded file is too large.");
        data.append(buffer, count);
    }
    return data;
}
#else
std::string downloadScp() {
    const auto write = +[](char* buffer, size_t size, size_t count, void* context) -> size_t {
        auto& data = *static_cast<std::string*>(context);
        if (size && count > (maxScpBytes - data.size()) / size) return 0;
        const auto bytes = size * count;
        data.append(buffer, bytes);
        return bytes;
    };
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
    if (!curl) throw std::runtime_error("Could not initialize HTTPS.");
    std::string data;
    curl_easy_setopt(curl.get(), CURLOPT_URL, "https://www.supercheckpartial.com/MASTER.SCP");
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "Morse Skimmer/0.3");
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl.get(), CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, write);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &data);
    if (curl_easy_perform(curl.get()) != CURLE_OK)
        throw std::runtime_error("Could not download the Super Check Partial file.");
    return data;
}
#endif

std::string utf8(const wxString& text) { return text.ToStdString(wxConvUTF8); }

const std::map<wxString, wxString>& tooltips() {
    static const std::map<wxString, wxString> values{
        {"Mode", "Choose 3 kHz audio, SDR I/Q, ExpertSDR TCI, or SDR Console as the receiver source."},
        {"SDR device", "Enter SoapySDR device arguments such as driver=rtlsdr, or leave blank to use the first device."},
        {"SDR bandwidth", "Choose how much spectrum to receive around the center. More bandwidth takes more processor time."},
        {"SDR center frequency (Hz)", "Set the RF frequency at the center of the waterfall."},
        {"SDR gain", "Leave blank for automatic gain. Otherwise enter a gain in dB, or elements such as LNA=16, VGA=20. SDRplay uses gain reductions, such as IFGR=40, RFGR=4."},
        {"SDR antenna", "Enter the antenna port name, or leave blank to use the driver's default."},
        {"SDR frequency correction (ppm)", "Correct the SDR's oscillator. Use a positive value if it runs fast."},
        {"SDR driver settings", "Enter driver settings such as rfnotch_ctrl=true, separated by commas."},
        {"CW pitch (Hz)", "Enter the audio tone produced at the CAT dial frequency. Use 0 for an SSB receiver tuned to the carrier."},
        {"Filter bandwidth (Hz, 0 = full)", "Limit audio decoding around the CW pitch. At 0 Hz pitch, the filter starts at the low end of the audio range. Use 0 bandwidth for the full range."},
        {"CW sideband", "Choose whether the CW signal is above or below the radio dial frequency."},
        {"I/Q center frequency (Hz)", "Set the RF center of an SDR I/Q stream, or leave blank to follow the CAT dial."},
        {"TCI host", "Enter the ExpertSDR computer name or IP address running the TCI server."},
        {"TCI port", "Enter the TCI server TCP port configured in ExpertSDR."},
        {"TCI receiver", "Choose which ExpertSDR receiver supplies audio or I/Q data."},
        {"TCI sample rate", "Choose the stream sample rate configured for the selected receiver in ExpertSDR."},
        {"SDRRepeater.dll", "Choose SDR Console's SDRRepeater.dll, or use automatic detection."},
        {"Data Repeater host", "Enter the computer name or IP address running SDR Console's Data Repeater."},
        {"Data Repeater TCP port", "Enter the TCP port configured for the SDR Console Data Repeater."},
        {"Local UDP listener port", "Choose the local UDP port that receives I/Q and frequency updates."},
        {"Capture from", "Choose a recording input, system playback loopback, or a running application's audio."},
        {"Input device", "Select the mono audio input or stereo I/Q input to capture."},
        {"Playback device", "Select the playback output to capture through loopback."},
        {"Playback application", "Select a running application whose audio should be captured."},
        {"Sample rate", "Match the capture device's sample rate; I/Q mode needs enough bandwidth for both channels."},
        {"Control backend", "Select the radio control service. Choose None to disable CAT control."},
        {"Host", "Enter the computer name or IP address of the selected radio control service."},
        {"Port", "Enter the TCP port used by the selected radio control service."},
        {"OmniRig rig", "Choose which OmniRig instance is connected to the radio."},
        {"N1MM UDP listen port", "Use the destination port configured for Radio broadcasts in N1MM Logger+."},
        {"N1MM radio", "Choose the radio or VFO number that supplies the receive frequency."},
        {"Decoder engine", "Choose which CW decoder reads the signals. Changing it restarts decoding."},
        {"Decoder limit", "Use a fixed decoder count or adjust the count based on CPU load."},
        {"Maximum decoders", "Set the maximum number of simultaneous CW decoders."},
        {"Decode only within the selected CW band plan", "Limit decoding to the selected region's CW segments when RF frequency is known."},
        {"HF band plan", "Choose the IARU regional CW segment plan used by the decoder filter."},
        {"Disable animations for Morse Skimmer windows", "Turn off window transition animations in Windows."},
        {"Callsign", "Enter the station callsign used to identify published DX spots."},
        {"First name", "Enter the operator's first name for the Telnet greeting."},
        {"QTH", "Enter the station's location for the Telnet greeting."},
        {"Grid locator", "Enter the station's Maidenhead locator for the Telnet greeting."},
        {"Enable Telnet server", "Start the optional Telnet DX cluster on the configured address and port."},
        {"Listen address (IPv4)", "Choose the local IPv4 address where the Telnet server accepts connections."},
        {"Telnet port", "Choose the TCP port used by the Telnet cluster."},
        {"Require a password", "Require Telnet clients to enter the password below when they connect."},
        {"Password", "Set the password required for Telnet connections."},
        {"Send only CQ spots", "Send only decoded spots marked as CQ calls."},
        {"Send spots directly over TCI", "Show decoded CW callsigns on a TCI server's panorama."},
        {"Use receiver's TCI connection", "Use the active TCI receiver connection for spots. Clear this to enter a different host and port."},
        {"Enable SKIMMER commands", "Allow authorized Telnet clients to control the receiver."},
        {"Restrict commands to one callsign", "Accept SKIMMER commands only from the callsign entered below."},
        {"Authorized callsign", "Enter the only callsign allowed to send SKIMMER commands."},
        {"Send spectrum data to N1MM Logger+", "Enable UDP spectrum and receiver-information broadcasts."},
        {"Source name", "Set the station name included in N1MM Logger+ spectrum messages."},
        {"Destination address (IPv4)", "Enter the IPv4 address of the N1MM Logger+ computer."},
        {"Destination port", "Enter the UDP port where N1MM Logger+ listens for spectrum messages."},
        {"Validation level", "Choose how much evidence is required before a decoded callsign is shown as verified."},
        {"Infer CQ from contest exchanges", "Mark a station as CQ on the bandmap and in spots after two matching sign-offs, such as TU W1AW or W1AW TEST. Two thank-yous require evidence of another contact between them."},
        {"Custom callsign file", "Choose an additional .dta, .scp, or plain-text callsign list."},
        {"Color by", "Color callsign labels by validation confidence or by logger status messages."},
    };
    return values;
}

wxString tooltipFor(const wxString& label) {
    const auto found = tooltips().find(label);
    return found == tooltips().end() ? wxString::Format(_("Configure %s in Settings."), wxGetTranslation(label))
                                     : wxGetTranslation(found->second);
}

struct Page {
    wxPanel* window;
    wxBoxSizer* layout;
    wxSizer* group = nullptr;
    wxFlexGridSizer* fields = nullptr;
    std::vector<std::pair<wxWindow*, wxStaticText*>> rowLabels;

    Page(wxNotebook& book, const wxString& title, bool scrollVertically = false)
        : window(nullptr), layout(new wxBoxSizer(wxVERTICAL)) {
        if (scrollVertically) {
            auto* scrolled = new wxScrolledWindow(&book, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL);
            scrolled->SetScrollRate(0, scrolled->FromDIP(12));
            window = scrolled;
        } else {
            window = new wxPanel(&book);
        }
        window->SetSizer(layout);
        book.AddPage(window, wxGetTranslation(title));
    }

    void section(const wxString& caption) {
        auto* box = new wxStaticBoxSizer(wxVERTICAL, window, wxGetTranslation(caption));
        layout->Add(box, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, window->FromDIP(12));
        group = box;
        fields = nullptr;
    }

    wxWindow* parent() const { return static_cast<wxStaticBoxSizer*>(group)->GetStaticBox(); }

    void row(const wxString& label, wxWindow* field, bool tooltipField = true) {
        if (!fields) {
            fields = new wxFlexGridSizer(2, window->FromDIP(7), window->FromDIP(10));
            fields->AddGrowableCol(1);
            group->Add(fields, 0, wxEXPAND | wxALL, window->FromDIP(8));
        }
        auto* caption = new wxStaticText(parent(), wxID_ANY, wxGetTranslation(label));
        const auto help = tooltipFor(label);
        if (tooltipField) field->SetToolTip(help);
        fields->Add(caption, 0, wxALIGN_CENTER_VERTICAL);
        fields->Add(field, 1, wxEXPAND);
        rowLabels.emplace_back(field, caption);
    }

    void showRow(wxWindow* field, bool show) {
        if (!field) return;
        const auto row = std::find_if(rowLabels.begin(), rowLabels.end(),
                                      [field](const auto& entry) { return entry.first == field; });
        if (row != rowLabels.end()) row->second->Show(show);
        field->Show(show);
    }

    wxTextCtrl* text(const wxString& label, const wxString& value, int length, long style = 0) {
        auto* field = new wxTextCtrl(parent(), wxID_ANY, value, wxDefaultPosition, wxDefaultSize, style);
        field->SetMaxLength(length);
        row(label, field);
        return field;
    }

    wxChoice* choice(const wxString& label, const wxArrayString& values, int value) {
        wxArrayString translatedValues;
        for (const auto& option : values) translatedValues.Add(wxGetTranslation(option));
        auto* field = new wxChoice(parent(), wxID_ANY, wxDefaultPosition, wxDefaultSize, translatedValues);
        field->SetSelection(value);
        row(label, field);
        return field;
    }

    wxSpinCtrl* number(const wxString& label, int value, int low, int high) {
        auto* field = new wxSpinCtrl(parent(), wxID_ANY, {}, wxDefaultPosition, wxDefaultSize,
                                     wxSP_ARROW_KEYS, low, high, value);
        row(label, field);
        return field;
    }

    wxCheckBox* check(const wxString& label, bool value) {
        auto* box = new wxCheckBox(parent(), wxID_ANY, wxGetTranslation(label));
        box->SetValue(value);
        box->SetToolTip(tooltipFor(label));
        group->Add(box, 0, wxLEFT | wxRIGHT | wxTOP | wxBOTTOM, window->FromDIP(6));
        fields = nullptr;
        return box;
    }

    wxStaticText* hint(const wxString& text) {
        auto* message = new wxStaticText(window, wxID_ANY, wxGetTranslation(text));
        message->Wrap(window->FromDIP(472));
        layout->Add(message, 0, wxALL | wxEXPAND, window->FromDIP(14));
        return message;
    }
};
}

AppSettings readAppSettings(const wxConfigBase& c) {
    AppSettings s;
    const auto integer = [&](const wxString& key, int value, long low, long high) {
        return static_cast<int>(std::clamp(c.ReadLong(key, value), low, high));
    };
    const auto string = [&](const wxString& key, const std::string& value) {
        return utf8(c.Read(key, wxString::FromUTF8(value)));
    };
    const auto mode = c.ReadLong("/Receiver/Mode", 0);
    if (mode == static_cast<long>(ReceiverMode::SdrIq)) s.mode = ReceiverMode::SdrIq;
    if (mode == static_cast<long>(ReceiverMode::SdrConsole)) s.mode = ReceiverMode::SdrConsole;
    if (mode == static_cast<long>(ReceiverMode::TciAf)) s.mode = ReceiverMode::TciAf;
    if (mode == static_cast<long>(ReceiverMode::TciIq)) s.mode = ReceiverMode::TciIq;
    if (mode == static_cast<long>(ReceiverMode::SpyServer)) s.mode = ReceiverMode::SpyServer;
    if (mode == static_cast<long>(ReceiverMode::SoapySdr)) s.mode = ReceiverMode::SoapySdr;
    s.inputName = c.Read("/Receiver/InputName", "").ToStdWstring();
    const auto legacySource = c.ReadBool("/Receiver/DesktopAudio", false) ? AudioSource::Desktop : AudioSource::Recording;
    const auto source = c.ReadLong("/Receiver/AudioSource", static_cast<long>(legacySource));
    s.audioSource = source >= 0 && source <= static_cast<long>(AudioSource::Application)
        ? static_cast<AudioSource>(source) : legacySource;
    s.playbackId = c.Read("/Receiver/PlaybackId", "").ToStdWstring();
    s.playbackApplication = c.Read("/Receiver/PlaybackApplication", "").ToStdWstring();
    const auto sampleRate = c.ReadLong("/Receiver/SampleRate", defaultAudioSampleRate);
    const auto deviceMode = isLocalMode(s.mode) ? s.mode : ReceiverMode::Audio;
    if (supportsSampleRate(deviceMode, sampleRate)) s.sampleRate = static_cast<int>(sampleRate);
    const auto backend = c.ReadLong("/Radio/Backend", 0);
#ifdef _WIN32
    constexpr auto lastBackend = RadioBackend::N1mm;
#else
    constexpr auto lastBackend = RadioBackend::Flrig;
#endif
    if (backend >= 0 && backend <= static_cast<long>(lastBackend))
        s.radio.backend = static_cast<RadioBackend>(backend);
    s.radio.host = c.Read("/Radio/Host", "127.0.0.1").ToStdWstring();
    s.radio.port = integer("/Radio/Port", 4532, 1, 65535);
    s.radio.rig = integer("/Radio/Rig", 1, 1, 2);
    s.radio.n1mmPort = integer("/Radio/N1mmPort", s.radio.n1mmPort, 1, 65535);
    s.radio.n1mmRadio = integer("/Radio/N1mmRadio", s.radio.n1mmRadio, 1, 2);
    s.sdrConsole.host = c.Read("/SdrConsole/Host", wxString(s.sdrConsole.host)).ToStdWstring();
    s.sdrConsole.port = integer("/SdrConsole/Port", s.sdrConsole.port, 1, 65535);
    s.sdrConsole.listener = integer("/SdrConsole/Listener", s.sdrConsole.listener, 1, 65535);
    s.sdrConsole.dllPath = c.Read("/SdrConsole/DllPath", "").ToStdWstring();
    s.spyServer.host = string("/SpyServer/Host", s.spyServer.host);
    s.spyServer.port = integer("/SpyServer/Port", s.spyServer.port, 1, 65535);
    wxLongLong_t spyCenter = 0;
    if (c.Read("/SpyServer/CenterHz", "0").ToLongLong(&spyCenter) &&
        spyCenter > 0 && spyCenter <= maxSpyServerFrequency)
        s.spyServer.centerHz = static_cast<std::uint32_t>(spyCenter);
    auto& soapy = s.soapySdr;
    soapy.device = string("/SoapySDR/Device", soapy.device);
    const auto soapyRate = c.ReadLong("/SoapySDR/SampleRate", soapy.sampleRate);
    if (std::find(soapySdrSampleRates.begin(), soapySdrSampleRates.end(), soapyRate) != soapySdrSampleRates.end())
        soapy.sampleRate = static_cast<int>(soapyRate);
    wxLongLong_t soapyCenter = 0;
    if (c.Read("/SoapySDR/CenterHz", "0").ToLongLong(&soapyCenter) && soapyCenter > 0 && soapyCenter <= 100000000000LL)
        soapy.centerHz = soapyCenter;
    soapy.antenna = string("/SoapySDR/Antenna", "");
    soapy.gain = string("/SoapySDR/Gain", "");
    soapy.options = string("/SoapySDR/Options", "");
    double ppm = 0;
    if (c.Read("/SoapySDR/PPM", "0").ToCDouble(&ppm) && std::abs(ppm) <= maxSoapySdrPpm) soapy.ppm = ppm;
    s.tci.host = string("/TCI/Host", s.tci.host);
    s.tci.port = integer("/TCI/Port", s.tci.port, 1, 65535);
    s.tci.receiver = integer("/TCI/Receiver", s.tci.receiver, 0, 1);
    const auto afRate = c.ReadLong("/TCI/AFSampleRate", s.tci.afSampleRate);
    const auto iqRate = c.ReadLong("/TCI/IQSampleRate", s.tci.iqSampleRate);
    if (supportsSampleRate(ReceiverMode::TciAf, afRate)) s.tci.afSampleRate = static_cast<int>(afRate);
    if (supportsSampleRate(ReceiverMode::TciIq, iqRate)) s.tci.iqSampleRate = static_cast<int>(iqRate);
    s.pitch = integer("/Receiver/Pitch", s.pitch, 0, 3000);
    s.filterBandwidth = integer("/Receiver/FilterBandwidth", 0, 0, 2900);
    if (s.filterBandwidth > 0 && s.filterBandwidth < 200) s.filterBandwidth = 200;
    s.lowerSideband = c.ReadBool("/Receiver/LowerSideband", false);
    wxLongLong_t center = 0;
    if (c.Read("/Receiver/CenterHz", "0").ToLongLong(&center) && center > 0 && center <= 100000000000LL)
        s.centerHz = center;
    auto& o = s.operatorInfo;
    o.callsign = normalizeCall(string("/Operator/Callsign", ""));
    o.name = string("/Operator/Name", "");
    o.qth = string("/Operator/QTH", "");
    o.grid = string("/Operator/Grid", "");
    auto& n = s.network;
    n.telnet = c.ReadBool("/Network/Telnet", false);
    n.bindAddress = string("/Network/BindAddress", n.bindAddress);
    n.port = integer("/Network/Port", n.port, 1, 65535);
    n.requirePassword = c.ReadBool("/Network/RequirePassword", false);
    n.password = string("/Network/Password", "");
    n.cqOnly = c.ReadBool("/Network/CQOnly", n.cqOnly);
    n.tciSpots = c.ReadBool("/Network/TCISpots", false);
    n.reuseTciForSpots = c.ReadBool("/Network/TCISpotUseReceiver", n.reuseTciForSpots);
    n.tciSpotEndpoint.host = string("/Network/TCISpotHost", n.tciSpotEndpoint.host);
    n.tciSpotEndpoint.port = integer("/Network/TCISpotPort", n.tciSpotEndpoint.port, 1, 65535);
    n.commands = c.ReadBool("/Network/Commands", false);
    n.restrictUser = c.ReadBool("/Network/RestrictUser", false);
    n.commandUser = string("/Network/CommandUser", "");
    n.spectrum = c.ReadBool("/Network/Spectrum", false);
    n.spectrumName = string("/Network/SpectrumName", n.spectrumName);
    n.destination = string("/Network/Destination", n.destination);
    n.destinationPort = integer("/Network/DestinationPort", n.destinationPort, 1, 65535);
    s.calls.level = static_cast<ValidationLevel>(integer("/Calls/Validation", 1, 0, 3));
    s.calls.contextualCq = c.ReadBool("/Calls/ContextualCQ", s.calls.contextualCq);
    s.calls.masterFile = c.Read("/Calls/MasterFile", "").ToStdWstring();
    s.calls.loggerColors = c.ReadBool("/Calls/LoggerColors", false);
    s.calls.holdSeconds = integer("/Calls/HoldSeconds", s.calls.holdSeconds, 1, maxCallsignHoldSeconds);
    s.misc.region = integer("/Misc/Region", 1, 1, 3);
    s.misc.maxDecoders = integer("/Misc/MaxDecoders", s.misc.maxDecoders, 1, std::numeric_limits<int>::max());
    s.misc.adaptive = c.ReadBool("/Misc/Adaptive", true);
    s.misc.cwOnly = c.ReadBool("/Misc/CWOnly", false);
    s.misc.disableAnimation = c.ReadBool("/Misc/DisableAnimation", false);
    // Older builds saved /Misc/DecoderEngine even for the implicit libmorsedec default.
    if (string("/Misc/DecoderEngineChoice", "") == "libmorsedec") s.misc.engine = DecoderEngine::Morsedec;
    s.misc.language = string("/Misc/Language", "system");
    if (s.misc.language != "system" && s.misc.language != "en" && s.misc.language != "zh_CN")
        s.misc.language = "system";
    return s;
}

void writeAppSettings(wxConfigBase& c, const AppSettings& s) {
    const auto string = [&](const wxString& key, const std::string& value) {
        c.Write(key, wxString::FromUTF8(value));
    };
    c.Write("/Receiver/Mode", static_cast<long>(s.mode));
    c.Write("/Receiver/InputName", wxString(s.inputName));
    c.Write("/Receiver/AudioSource", static_cast<long>(s.audioSource));
    c.Write("/Receiver/DesktopAudio", s.audioSource == AudioSource::Desktop);
    c.Write("/Receiver/PlaybackId", wxString(s.playbackId));
    c.Write("/Receiver/PlaybackApplication", wxString(s.playbackApplication));
    c.Write("/Receiver/SampleRate", static_cast<long>(s.sampleRate));
    c.Write("/Receiver/Pitch", static_cast<long>(s.pitch));
    c.Write("/Receiver/FilterBandwidth", static_cast<long>(s.filterBandwidth));
    c.Write("/Receiver/LowerSideband", s.lowerSideband);
    c.Write("/Receiver/CenterHz", wxString::Format("%lld", static_cast<long long>(s.centerHz)));
    c.Write("/Radio/Backend", static_cast<long>(s.radio.backend));
    c.Write("/Radio/Host", wxString(s.radio.host));
    c.Write("/Radio/Port", static_cast<long>(s.radio.port));
    c.Write("/Radio/Rig", static_cast<long>(s.radio.rig));
    c.Write("/Radio/N1mmPort", static_cast<long>(s.radio.n1mmPort));
    c.Write("/Radio/N1mmRadio", static_cast<long>(s.radio.n1mmRadio));
    c.Write("/SdrConsole/Host", wxString(s.sdrConsole.host));
    c.Write("/SdrConsole/Port", static_cast<long>(s.sdrConsole.port));
    c.Write("/SdrConsole/Listener", static_cast<long>(s.sdrConsole.listener));
    c.Write("/SdrConsole/DllPath", wxString(s.sdrConsole.dllPath));
    string("/SpyServer/Host", s.spyServer.host);
    c.Write("/SpyServer/Port", static_cast<long>(s.spyServer.port));
    c.Write("/SpyServer/CenterHz", wxString::Format("%u", static_cast<unsigned>(s.spyServer.centerHz)));
    string("/SoapySDR/Device", s.soapySdr.device);
    c.Write("/SoapySDR/SampleRate", static_cast<long>(s.soapySdr.sampleRate));
    c.Write("/SoapySDR/CenterHz", wxString::Format("%lld", static_cast<long long>(s.soapySdr.centerHz)));
    string("/SoapySDR/Antenna", s.soapySdr.antenna);
    string("/SoapySDR/Gain", s.soapySdr.gain);
    string("/SoapySDR/Options", s.soapySdr.options);
    c.Write("/SoapySDR/PPM", wxString::FromCDouble(s.soapySdr.ppm));
    c.Write("/TCI/Host", wxString::FromUTF8(s.tci.host));
    c.Write("/TCI/Port", static_cast<long>(s.tci.port));
    c.Write("/TCI/Receiver", static_cast<long>(s.tci.receiver));
    c.Write("/TCI/AFSampleRate", static_cast<long>(s.tci.afSampleRate));
    c.Write("/TCI/IQSampleRate", static_cast<long>(s.tci.iqSampleRate));
    const auto& o = s.operatorInfo;
    string("/Operator/Callsign", o.callsign);
    string("/Operator/Name", o.name);
    string("/Operator/QTH", o.qth);
    string("/Operator/Grid", o.grid);
    const auto& n = s.network;
    c.Write("/Network/Telnet", n.telnet);
    string("/Network/BindAddress", n.bindAddress);
    c.Write("/Network/Port", static_cast<long>(n.port));
    c.Write("/Network/RequirePassword", n.requirePassword);
    string("/Network/Password", n.password);
    c.Write("/Network/CQOnly", n.cqOnly);
    c.Write("/Network/TCISpots", n.tciSpots);
    c.Write("/Network/TCISpotUseReceiver", n.reuseTciForSpots);
    c.Write("/Network/TCISpotHost", wxString::FromUTF8(n.tciSpotEndpoint.host));
    c.Write("/Network/TCISpotPort", static_cast<long>(n.tciSpotEndpoint.port));
    c.Write("/Network/Commands", n.commands);
    c.Write("/Network/RestrictUser", n.restrictUser);
    string("/Network/CommandUser", n.commandUser);
    c.Write("/Network/Spectrum", n.spectrum);
    string("/Network/SpectrumName", n.spectrumName);
    string("/Network/Destination", n.destination);
    c.Write("/Network/DestinationPort", static_cast<long>(n.destinationPort));
    c.Write("/Calls/Validation", static_cast<long>(s.calls.level));
    c.Write("/Calls/ContextualCQ", s.calls.contextualCq);
    c.Write("/Calls/MasterFile", wxString(s.calls.masterFile));
    c.Write("/Calls/LoggerColors", s.calls.loggerColors);
    c.Write("/Calls/HoldSeconds", static_cast<long>(s.calls.holdSeconds));
    c.Write("/Misc/Region", static_cast<long>(s.misc.region));
    c.Write("/Misc/MaxDecoders", static_cast<long>(s.misc.maxDecoders));
    c.Write("/Misc/Adaptive", s.misc.adaptive);
    c.Write("/Misc/CWOnly", s.misc.cwOnly);
    c.Write("/Misc/DisableAnimation", s.misc.disableAnimation);
    string("/Misc/DecoderEngineChoice", s.misc.engine == DecoderEngine::Vail ? "vail" : "libmorsedec");
    c.Write("/Misc/Language", wxString::FromUTF8(s.misc.language));
}

void setWindowTransitions(wxTopLevelWindow& window, bool disabled) {
#ifdef _WIN32
    const BOOL value = disabled;
    DwmSetWindowAttribute(static_cast<HWND>(window.GetHandle()), DWMWA_TRANSITIONS_FORCEDISABLED,
                          &value, sizeof(value));
#else
    (void)window;
    (void)disabled;
#endif
}

void showAppSettings(wxTopLevelWindow& parent, const AppSettings& s,
                     const wxString& scpFile,
                     const std::function<void(AppSettings)>& apply,
                     const std::function<void()>& callsUpdated,
                     const std::function<void(const RadioSettings&)>& prepareCatTest) {
    wxDialog dialog(&parent, wxID_ANY, _("Settings"), wxDefaultPosition, wxDefaultSize,
                    wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
    setWindowTransitions(dialog, s.misc.disableAnimation);
    auto* body = new wxBoxSizer(wxVERTICAL);
    auto* book = new wxNotebook(&dialog, wxID_ANY);
    body->Add(book, 1, wxALL | wxEXPAND, dialog.FromDIP(10));

    Page radio(*book, "Radio");
    radio.section("Receiver");
    wxArrayString modes{"3 kHz radio", "SDR I/Q (IF)", "TCI AF (SunSDR2 AF)", "TCI IQ (SunSDR2 IQ)", "SpyServer"};
    std::vector<ReceiverMode> receiverModes{ReceiverMode::Audio, ReceiverMode::SdrIq, ReceiverMode::TciAf,
                                            ReceiverMode::TciIq, ReceiverMode::SpyServer};
    if (soapySdrAvailable() || s.mode == ReceiverMode::SoapySdr) {
        modes.Add(soapySdrAvailable() ? "SoapySDR" : "SoapySDR (unavailable)");
        receiverModes.push_back(ReceiverMode::SoapySdr);
    }
#ifdef _WIN32
    constexpr bool sdrConsole = true;
    modes.Add("SDRConsole V3");
    receiverModes.push_back(ReceiverMode::SdrConsole);
#else
    constexpr bool sdrConsole = false;
#endif
    const auto selectedMode = s.mode == ReceiverMode::SdrConsole && !sdrConsole ? ReceiverMode::SdrIq : s.mode;
    auto* mode = radio.choice("Mode", modes, std::find(receiverModes.begin(), receiverModes.end(), selectedMode) -
                                             receiverModes.begin());
    const auto currentMode = [&] { return receiverModes.at(mode->GetSelection()); };
    auto* pitch = radio.number("CW pitch (Hz)", s.pitch, 0, 3000);
    auto* bandwidth = radio.number("Filter bandwidth (Hz, 0 = full)", s.filterBandwidth, 0, 2900);
    auto* sideband = radio.choice("CW sideband", {"Upper", "Lower"}, s.lowerSideband ? 1 : 0);
    auto* center = radio.text("I/Q center frequency (Hz)", s.centerHz ? wxString::Format("%lld",
                              static_cast<long long>(s.centerHz)) : wxString{}, 12);
    center->SetHint(_("Use CAT dial frequency"));
    auto* centerHint = radio.hint("Leave the center frequency blank to follow the radio's CAT dial frequency.");
    auto* tciHost = radio.text("TCI host", wxString::FromUTF8(s.tci.host), 255);
    auto* tciPort = radio.number("TCI port", s.tci.port, 1, 65535);
    auto* tciReceiver = radio.choice("TCI receiver", {"RX1", "RX2"}, s.tci.receiver);
    const auto rateChoice = [&](const auto& rates, int initial) {
        wxArrayString names;
        for (int rate : rates) names.Add(wxString::Format(_("%d Hz"), rate));
        return radio.choice("TCI sample rate", names, std::find(rates.begin(), rates.end(), initial) - rates.begin());
    };
    auto* tciAfRate = rateChoice(tciAfSampleRates, s.tci.afSampleRate);
    auto* tciIqRate = rateChoice(tciIqSampleRates, s.tci.iqSampleRate);
    auto* spyHost = radio.text("SpyServer host", wxString::FromUTF8(s.spyServer.host), 255);
    auto* spyPort = radio.number("SpyServer port", s.spyServer.port, 1, 65535);
    auto* spyCenter = radio.text("SpyServer center frequency (Hz)", s.spyServer.centerHz
        ? wxString::Format("%u", static_cast<unsigned>(s.spyServer.centerHz)) : wxString{}, 10);
    spyCenter->SetHint(_("Use the server's current frequency"));
    auto* soapyDeviceRow = new wxPanel(radio.parent());
    auto* soapyDeviceLayout = new wxBoxSizer(wxHORIZONTAL);
    soapyDeviceRow->SetSizer(soapyDeviceLayout);
    auto* soapyDevice = new wxTextCtrl(soapyDeviceRow, wxID_ANY, wxString::FromUTF8(s.soapySdr.device));
    soapyDevice->SetHint(_("First available device"));
    soapyDevice->SetToolTip(tooltipFor("SDR device"));
    soapyDeviceLayout->Add(soapyDevice, 1, wxALIGN_CENTER_VERTICAL);
    auto* soapyFind = new wxButton(soapyDeviceRow, wxID_ANY, _("Find..."));
    soapyFind->SetToolTip(_("List the connected SDRs."));
    soapyDeviceLayout->Add(soapyFind, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, radio.window->FromDIP(6));
    radio.row("SDR device", soapyDeviceRow, false);
    wxArrayString soapyRates;
    for (const int rate : soapySdrSampleRates) soapyRates.Add(wxString::Format("%d kHz", rate / 1000));
    auto* soapyRate = radio.choice("SDR bandwidth", soapyRates,
        static_cast<int>(std::find(soapySdrSampleRates.begin(), soapySdrSampleRates.end(), s.soapySdr.sampleRate) -
                         soapySdrSampleRates.begin()));
    auto* soapyCenter = radio.text("SDR center frequency (Hz)",
        wxString::Format("%lld", static_cast<long long>(s.soapySdr.centerHz)), 12);
    auto* soapyGain = radio.text("SDR gain", wxString::FromUTF8(s.soapySdr.gain), 255);
    soapyGain->SetHint(_("Automatic"));
    auto* soapyAntenna = radio.text("SDR antenna", wxString::FromUTF8(s.soapySdr.antenna), 255);
    soapyAntenna->SetHint(_("Driver default"));
    auto* soapyPpm = radio.text("SDR frequency correction (ppm)", wxString::FromCDouble(s.soapySdr.ppm), 12);
    auto* soapyOptions = radio.text("SDR driver settings", wxString::FromUTF8(s.soapySdr.options), 1024);
    soapyFind->Bind(wxEVT_BUTTON, [&dialog, soapyDevice](wxCommandEvent&) {
        const auto title = _("Find SDRs");
        try {
            std::vector<SoapySdrDevice> found;
            {
                wxProgressDialog progress(title, _("Looking for SDRs..."), 100, &dialog, wxPD_APP_MODAL);
                auto pending = std::async(std::launch::async, soapySdrDevices);
                while (pending.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) progress.Pulse();
                found = pending.get();
            }
            if (found.empty()) throw std::runtime_error("No SDR was found. Check its connection and SoapySDR driver.");
            wxArrayString labels;
            for (const auto& sdr : found) labels.Add(wxString::FromUTF8(sdr.label));
            const int selected = wxGetSingleChoiceIndex(_("Choose an SDR."), title, labels, &dialog);
            if (selected >= 0) soapyDevice->SetValue(wxString::FromUTF8(found[selected].arguments));
        } catch (const std::exception& error) {
            wxMessageBox(exceptionMessage(error), title, wxOK | messageIcon(wxICON_WARNING), &dialog);
        }
    });
    wxTextCtrl* consoleHost = nullptr;
    wxSpinCtrl* consolePort = nullptr;
    wxSpinCtrl* consoleListener = nullptr;
    wxStaticText* consoleHint = nullptr;
    wxPanel* consolePathRow = nullptr;
    wxFilePickerCtrl* consolePath = nullptr;
    wxButton* autoDetect = nullptr;
    if (sdrConsole) {
        consolePathRow = new wxPanel(radio.parent());
        auto* pathLayout = new wxBoxSizer(wxHORIZONTAL);
        consolePathRow->SetSizer(pathLayout);
        consolePath = new wxFilePickerCtrl(consolePathRow, wxID_ANY, wxString(s.sdrConsole.dllPath),
                                           _("Select SDRRepeater.dll"), _("SDRRepeater.dll|SDRRepeater.dll"),
                                           wxDefaultPosition, wxDefaultSize,
                                           wxFLP_OPEN | wxFLP_FILE_MUST_EXIST | wxFLP_USE_TEXTCTRL);
        consolePath->SetToolTip(tooltipFor("SDRRepeater.dll"));
        consolePath->GetTextCtrl()->SetEditable(false);
        consolePath->GetTextCtrl()->SetToolTip(tooltipFor("SDRRepeater.dll"));
        consolePath->GetTextCtrl()->SetHint(_("Automatic"));
        pathLayout->Add(consolePath, 1, wxEXPAND);
        autoDetect = new wxButton(consolePathRow, wxID_ANY, _("Auto-detect"));
        autoDetect->SetToolTip(_("Clear the custom DLL path and look beside the running SDR Console, then in its registered and default folders."));
        pathLayout->Add(autoDetect, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, radio.window->FromDIP(6));
        radio.row("SDRRepeater.dll", consolePathRow, false);
        consoleHost = radio.text("Data Repeater host", wxString(s.sdrConsole.host), 255);
        consolePort = radio.number("Data Repeater TCP port", s.sdrConsole.port, 1, 65535);
        consoleListener = radio.number("Local UDP listener port", s.sdrConsole.listener, 1, 65535);
        consoleHint = radio.hint("Start the Data Repeater in SDR Console. To tune from Morse Skimmer, configure the CAT tab.");
    }

    Page audio(*book, "Audio");
    audio.section("Audio source");
    const bool desktopAvailable = desktopAudioAvailable();
    const bool applicationAvailable = applicationAudioAvailable();
    wxArrayString sourceNames{"Recording device"};
    std::vector<AudioSource> audioSources{AudioSource::Recording};
    if (desktopAvailable || s.audioSource == AudioSource::Desktop) {
        sourceNames.Add(desktopAvailable ? "Desktop playback (loopback)" : "Desktop playback (unavailable)");
        audioSources.push_back(AudioSource::Desktop);
    }
    if (applicationAvailable || s.audioSource == AudioSource::Application) {
        sourceNames.Add(applicationAvailable ? "Application playback" : "Application playback (unavailable)");
        audioSources.push_back(AudioSource::Application);
    }
    const auto selectedSource = std::find(audioSources.begin(), audioSources.end(), s.audioSource);
    auto* source = audioSources.size() > 1
        ? audio.choice("Capture from", sourceNames, static_cast<int>(selectedSource - audioSources.begin())) : nullptr;
    wxArrayString devices{"Default recording device"};
    wxString inputError, playbackError, applicationError;
    try {
        for (const auto& device : audioInputs()) {
            auto name = wxString::FromUTF8(device.name);
            if (name.empty()) name = wxString(device.name.c_str(), wxConvLibc);
            if (devices.Index(name) == wxNOT_FOUND) devices.Add(name);
        }
    } catch (const std::exception& e) {
        inputError = wxString::FromUTF8(e.what());
    }
    const wxString savedDevice(s.inputName);
    if (!savedDevice.empty() && devices.Index(savedDevice) == wxNOT_FOUND) devices.Add(savedDevice);
    auto* device = audio.choice("Input device", devices, savedDevice.empty() ? 0 : devices.Index(savedDevice));
    wxChoice* playback = nullptr;
    std::vector<std::wstring> playbackIds{L""};
    if (desktopAvailable) {
        int selected = 0;
        wxArrayString outputs{"Default playback device"};
        try {
            for (const auto& output : desktopAudioOutputs()) {
                if (output.id == s.playbackId) selected = outputs.GetCount();
                outputs.Add(wxString(output.name));
                playbackIds.push_back(output.id);
            }
        } catch (const std::exception& e) {
            playbackError = wxString::FromUTF8(e.what());
        }
        if (!selected && !s.playbackId.empty()) {
            selected = outputs.GetCount();
            outputs.Add("Previously selected playback device (unavailable)");
            playbackIds.push_back(s.playbackId);
        }
        playback = audio.choice("Playback device", outputs, selected);
    }
    wxChoice* application = nullptr;
    std::vector<std::wstring> applicationPaths{L""};
    if (applicationAvailable) {
        wxArrayString apps{"Select a running application"};
        int selected = 0;
        try {
            const auto running = applicationAudioSources();
            for (const auto& app : running) {
                if (app.id == s.playbackApplication) selected = apps.GetCount();
                const auto sameName = std::count_if(running.begin(), running.end(),
                    [&](const auto& candidate) { return candidate.name == app.name; });
                apps.Add(wxString(sameName == 1 ? app.name : app.id));
                applicationPaths.push_back(app.id);
            }
        } catch (const std::exception& e) {
            applicationError = wxString::FromUTF8(e.what());
        }
        if (!selected && !s.playbackApplication.empty()) {
            selected = apps.GetCount();
            apps.Add(wxString(s.playbackApplication) + " (closed)");
            applicationPaths.push_back(s.playbackApplication);
        }
        application = audio.choice("Playback application", apps, selected);
    }
    auto* sampleRate = audio.choice("Sample rate", {}, wxNOT_FOUND);
    std::vector<int> selectableRates;
    const auto showSampleRates = [&] {
        const int previous = sampleRate->GetSelection() == wxNOT_FOUND
            ? s.sampleRate : selectableRates.at(sampleRate->GetSelection());
        const auto receiverMode = currentMode();
        if (!isLocalMode(receiverMode)) return;
        const int rate = supportsSampleRate(receiverMode, previous) ? previous : defaultAudioSampleRate;
        selectableRates.clear();
        sampleRate->Clear();
        for (const int candidate : audioSampleRates) {
            if (!supportsSampleRate(receiverMode, candidate)) continue;
            selectableRates.push_back(candidate);
            const auto index = sampleRate->Append(wxString::Format(_("%d Hz"), candidate));
            if (candidate == rate) sampleRate->SetSelection(index);
        }
    };
    showSampleRates();
    auto* audioHint = audio.hint("Use mono audio for a 3 kHz radio, or stereo audio carrying I and Q for SDR I/Q (IF).");
    auto* inputHint = inputError.empty() ? nullptr : audio.hint(inputError);
    auto* playbackHint = playbackError.empty() ? nullptr : audio.hint(playbackError);
    auto* applicationHint = application ? audio.hint(applicationError.empty()
        ? wxString("For silent playback, mute the speakers and leave the selected application unmuted in Volume Mixer.")
        : applicationError) : nullptr;
    const auto showAudioSource = [&] {
        const auto selected = source ? audioSources.at(source->GetSelection()) : AudioSource::Recording;
        const bool localAudio = isLocalMode(currentMode());
        audio.showRow(sampleRate, localAudio);
        audio.showRow(source, localAudio);
        audio.showRow(device, localAudio && selected == AudioSource::Recording);
        audio.showRow(playback, localAudio && selected == AudioSource::Desktop);
        audio.showRow(application, localAudio && selected == AudioSource::Application);
        audioHint->Show(localAudio);
        if (inputHint) inputHint->Show(localAudio && selected == AudioSource::Recording);
        if (playbackHint) playbackHint->Show(localAudio && selected == AudioSource::Desktop);
        if (applicationHint) applicationHint->Show(localAudio && selected == AudioSource::Application);
        audio.window->Layout();
    };
    if (source) source->Bind(wxEVT_CHOICE, [&](wxCommandEvent&) { showAudioSource(); });

    Page cat(*book, "CAT");
    cat.section("Radio control");
    wxArrayString backends{"None", "rigctld / Hamlib", "FLrig"};
#ifdef _WIN32
    backends.Add("OmniRig");
    backends.Add(_("N1MM UDP Broadcast (read-only)"));
#endif
    auto* backend = cat.choice("Control backend", backends, static_cast<int>(s.radio.backend));
    auto* host = cat.text("Host", wxString(s.radio.host), 255);
    auto* port = cat.number("Port", s.radio.port, 1, 65535);
    wxChoice* rig = nullptr;
    wxSpinCtrl* n1mmPort = nullptr;
    wxChoice* n1mmRadio = nullptr;
    wxStaticText* n1mmHint = nullptr;
#ifdef _WIN32
    rig = cat.choice("OmniRig rig", {"Rig 1", "Rig 2"}, s.radio.rig - 1);
    n1mmPort = cat.number("N1MM UDP listen port", s.radio.n1mmPort, 1, 65535);
    n1mmRadio = cat.choice("N1MM radio", {"Radio 1", "Radio 2"}, s.radio.n1mmRadio - 1);
    n1mmHint = cat.hint("In N1MM Logger+, enable Radio on the Broadcast Data tab and send it to this computer and port.");
#endif
    auto* testCat = new wxButton(cat.parent(), wxID_ANY, _("Test"));
    testCat->SetToolTip(_("Read the dial frequency using these CAT settings."));
    cat.group->Add(testCat, 0, wxALIGN_RIGHT | wxLEFT | wxRIGHT | wxBOTTOM, dialog.FromDIP(8));
    const auto readCatSettings = [&] {
        return RadioSettings{static_cast<RadioBackend>(backend->GetSelection()),
                             host->GetValue().Trim().Trim(false).ToStdWstring(),
                             static_cast<unsigned short>(port->GetValue()),
                             rig ? rig->GetSelection() + 1 : s.radio.rig,
                             n1mmPort ? static_cast<unsigned short>(n1mmPort->GetValue()) : s.radio.n1mmPort,
                             n1mmRadio ? n1mmRadio->GetSelection() + 1 : s.radio.n1mmRadio};
    };
    auto* consoleCatHint = sdrConsole ? cat.hint("CAT controls the dial. Data Repeater supplies the I/Q center frequency.") : nullptr;
    auto* tciCatHint = cat.hint("TCI controls VFO A. TCI I/Q uses the DDS frequency as its center.");
    auto* spyCatHint = cat.hint("SpyServer tunes the I/Q center directly.");
    auto* soapyCatHint = cat.hint("Morse Skimmer tunes the SDR directly.");
    const auto showCatBackend = [&] {
        const auto choice = static_cast<RadioBackend>(backend->GetSelection());
        const bool catEnabled = !isServerTuned(currentMode());
        const bool networked = catEnabled && (choice == RadioBackend::Rigctld || choice == RadioBackend::Flrig);
        const bool n1mm = catEnabled && choice == RadioBackend::N1mm;
        cat.showRow(backend, catEnabled);
        cat.showRow(host, networked);
        cat.showRow(port, networked);
        cat.showRow(rig, catEnabled && choice == RadioBackend::OmniRig);
        cat.showRow(n1mmPort, n1mm);
        cat.showRow(n1mmRadio, n1mm);
        testCat->Show(catEnabled);
        testCat->Enable(choice != RadioBackend::None);
        if (n1mmHint) n1mmHint->Show(n1mm);
        if (consoleCatHint) consoleCatHint->Show(currentMode() == ReceiverMode::SdrConsole);
        tciCatHint->Show(isTciMode(currentMode()));
        spyCatHint->Show(currentMode() == ReceiverMode::SpyServer);
        soapyCatHint->Show(currentMode() == ReceiverMode::SoapySdr);
        cat.window->Layout();
    };
    backend->Bind(wxEVT_CHOICE, [&](wxCommandEvent&) {
        if (backend->GetSelection() == 2 && port->GetValue() == 4532) port->SetValue(12345);
        if (backend->GetSelection() == 1 && port->GetValue() == 12345) port->SetValue(4532);
        showCatBackend();
    });
    testCat->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        const auto radio = readCatSettings();
        const auto title = _("CAT test");
        try {
            if ((radio.backend == RadioBackend::Rigctld || radio.backend == RadioBackend::Flrig) && radio.host.empty()) {
                host->SetFocus();
                throw std::runtime_error("Enter the CAT server host.");
            }
            prepareCatTest(radio);
            std::int64_t hz;
            {
                const auto description = radio.backend == RadioBackend::N1mm
                    ? _("Waiting for N1MM Radio broadcasts") : _("Reading dial...");
                wxProgressDialog progress(title, description, 100, &dialog, wxPD_APP_MODAL);
                auto pending = std::async(std::launch::async, testCatFrequency, radio);
                while (pending.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready)
                    progress.Pulse();
                hz = pending.get();
            }
            wxMessageBox(wxString::Format(_("Receive frequency: %.3f kHz"), hz / 1000.0), title,
                         wxOK | messageIcon(wxICON_INFORMATION), &dialog);
        } catch (const std::exception& error) {
            wxMessageBox(exceptionMessage(error), title, wxOK | messageIcon(wxICON_WARNING), &dialog);
        }
    });
    const auto showReceiverMode = [&] {
        const auto selected = currentMode();
        const bool console = selected == ReceiverMode::SdrConsole;
        const bool spy = selected == ReceiverMode::SpyServer;
        radio.showRow(pitch, isAudioMode(selected));
        radio.showRow(bandwidth, isAudioMode(selected));
        radio.showRow(sideband, isAudioMode(selected));
        radio.showRow(center, selected == ReceiverMode::SdrIq);
        centerHint->Show(selected == ReceiverMode::SdrIq);
        radio.showRow(tciHost, isTciMode(selected));
        radio.showRow(tciPort, isTciMode(selected));
        radio.showRow(tciReceiver, isTciMode(selected));
        radio.showRow(tciAfRate, selected == ReceiverMode::TciAf);
        radio.showRow(tciIqRate, selected == ReceiverMode::TciIq);
        radio.showRow(spyHost, spy);
        radio.showRow(spyPort, spy);
        radio.showRow(spyCenter, spy);
        for (wxWindow* field : std::initializer_list<wxWindow*>{soapyDeviceRow, soapyRate, soapyCenter, soapyGain,
                                                                soapyAntenna, soapyPpm, soapyOptions})
            radio.showRow(field, selected == ReceiverMode::SoapySdr);
        radio.showRow(consolePathRow, console);
        radio.showRow(consoleHost, console);
        radio.showRow(consolePort, console);
        radio.showRow(consoleListener, console);
        if (consoleHint) consoleHint->Show(console);
        radio.window->Layout();
        showSampleRates();
        showAudioSource();
        showCatBackend();
    };
    mode->Bind(wxEVT_CHOICE, [&](wxCommandEvent&) { showReceiverMode(); });
    if (autoDetect) {
        autoDetect->Bind(wxEVT_BUTTON, [consolePath, &dialog](wxCommandEvent&) {
            consolePath->SetPath({});
            const auto path = detectSdrConsoleRepeater();
            if (path.empty()) {
                wxMessageBox(_("Could not find SDRRepeater.dll. Start SDR Console and try again, or select the DLL manually."),
                             _("Auto-detect"), wxOK | messageIcon(wxICON_WARNING), &dialog);
            } else {
                wxMessageBox(wxString::Format(_("Found SDRRepeater.dll at\n%s"), wxString(path)),
                             _("Auto-detect"), wxOK | messageIcon(wxICON_INFORMATION), &dialog);
            }
        });
    }

    Page misc(*book, "Misc");
    misc.section("Decoder");
    auto* engine = misc.choice("Decoder engine", {"libmorsedec", "vail"}, static_cast<int>(s.misc.engine));
    auto* adaptive = misc.choice("Decoder limit", {"Fixed", "Adaptive (CPU-based)"}, s.misc.adaptive ? 1 : 0);
    auto* limit = misc.number("Maximum decoders", s.misc.maxDecoders, 1, std::numeric_limits<int>::max());
    auto* cwOnly = misc.check("Decode only within the selected CW band plan", s.misc.cwOnly);
    auto* region = misc.choice("HF band plan", {"IARU Region 1", "IARU Region 2", "IARU Region 3"},
                               s.misc.region - 1);
    wxCheckBox* transitions = nullptr;
#ifdef _WIN32
    misc.section("Windows");
    transitions = misc.check("Disable animations for Morse Skimmer windows", s.misc.disableAnimation);
#endif
    misc.hint("CW band filtering requires a known RF frequency. The whole span is decoded when the frequency is unknown. The waterfall continues while decoding is outside the selected CW segments.");

    Page op(*book, "Operator");
    op.section("Station identity");
    auto* call = op.text("Callsign", wxString::FromUTF8(s.operatorInfo.callsign), 19);
    auto* name = op.text("First name", wxString::FromUTF8(s.operatorInfo.name), 64);
    auto* qth = op.text("QTH", wxString::FromUTF8(s.operatorInfo.qth), 96);
    auto* grid = op.text("Grid locator", wxString::FromUTF8(s.operatorInfo.grid), 12);
    op.hint("The Telnet greeting uses this identity. Enter a callsign to publish DX spots.");

    const auto& n = s.network;
    Page net(*book, "Network", true);
    net.section("Telnet server");
    auto* telnet = net.check("Enable Telnet server", n.telnet);
    auto* address = net.text("Listen address (IPv4)", wxString::FromUTF8(n.bindAddress), 64);
    auto* telnetPort = net.number("Telnet port", n.port, 1, 65535);
    auto* requirePassword = net.check("Require a password", n.requirePassword);
    auto* password = net.text("Password", wxString::FromUTF8(n.password), 128, wxTE_PASSWORD);
    auto* commands = net.check("Enable SKIMMER commands", n.commands);
    auto* restrictUser = net.check("Restrict commands to one callsign", n.restrictUser);
    auto* commandUser = net.text("Authorized callsign", wxString::FromUTF8(n.commandUser), 19);
    net.section("Spot output");
    auto* tciSpots = net.check("Send spots directly over TCI", n.tciSpots);
    auto* reuseTci = net.check("Use receiver's TCI connection", n.reuseTciForSpots);
    auto* spotEndpointRow = new wxPanel(net.parent());
    auto* spotEndpointLayout = new wxBoxSizer(wxHORIZONTAL);
    auto* spotHost = new wxTextCtrl(spotEndpointRow, wxID_ANY, wxString::FromUTF8(n.tciSpotEndpoint.host));
    spotHost->SetMaxLength(255);
    spotHost->SetToolTip(tooltipFor("TCI host"));
    auto* spotPort = new wxSpinCtrl(spotEndpointRow, wxID_ANY, {}, wxDefaultPosition, wxDefaultSize,
                                    wxSP_ARROW_KEYS, 1, 65535, n.tciSpotEndpoint.port);
    spotPort->SetToolTip(tooltipFor("TCI port"));
    auto* testSpotEndpoint = new wxButton(spotEndpointRow, wxID_ANY, _("Test connection"));
    spotEndpointLayout->Add(spotHost, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, net.window->FromDIP(6));
    spotEndpointLayout->Add(spotPort, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, net.window->FromDIP(6));
    spotEndpointLayout->Add(testSpotEndpoint, 0, wxALIGN_CENTER_VERTICAL);
    spotEndpointRow->SetSizer(spotEndpointLayout);
    net.row("TCI spot endpoint", spotEndpointRow, false);
    const auto readSpotEndpoint = [&] {
        return TciEndpoint{utf8(spotHost->GetValue().Trim().Trim(false)), static_cast<unsigned short>(spotPort->GetValue())};
    };
    testSpotEndpoint->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        const auto endpoint = reuseTci->GetValue()
            ? TciEndpoint{utf8(tciHost->GetValue().Trim().Trim(false)), static_cast<unsigned short>(tciPort->GetValue())}
            : readSpotEndpoint();
        try {
            {
                wxProgressDialog progress(_("Test connection"), _("Connecting to the TCI server..."), 100, &dialog,
                                          wxPD_APP_MODAL);
                auto pending = std::async(std::launch::async, [endpoint] {
                    TciSpotClient client(endpoint);
                    do {
                        client.service();
                        if (client.ready()) return;
                        std::this_thread::sleep_for(std::chrono::milliseconds(15));
                    } while (true);
                });
                while (pending.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready)
                    progress.Pulse();
                pending.get();
            }
            wxMessageBox(_("The TCI server is ready."), _("Test connection"), wxOK | messageIcon(wxICON_INFORMATION), &dialog);
        } catch (const std::exception& error) {
            wxMessageBox(exceptionMessage(error), _("Test connection"),
                         wxOK | messageIcon(wxICON_WARNING), &dialog);
        }
    });
    auto* cqOnly = net.check("Send only CQ spots", n.cqOnly);
    net.section("UDP spectrum");
    auto* spectrum = net.check("Send spectrum data to N1MM Logger+", n.spectrum);
    auto* sourceName = net.text("Source name", wxString::FromUTF8(n.spectrumName), 64);
    auto* destination = net.text("Destination address (IPv4)", wxString::FromUTF8(n.destination), 255);
    auto* udpPort = net.number("Destination port", n.destinationPort, 1, 65535);
    const auto enableNetwork = [&] {
        const bool enabled = telnet->GetValue();
        address->Enable(enabled);
        telnetPort->Enable(enabled);
        requirePassword->Enable(enabled);
        password->Enable(enabled && requirePassword->GetValue());
        cqOnly->Enable(enabled || tciSpots->GetValue());
        spotHost->Enable(!reuseTci->GetValue());
        spotPort->Enable(!reuseTci->GetValue());
        commands->Enable(enabled);
        restrictUser->Enable(enabled && commands->GetValue());
        commandUser->Enable(enabled && commands->GetValue() && restrictUser->GetValue());
        sourceName->Enable(spectrum->GetValue());
        destination->Enable(spectrum->GetValue());
        udpPort->Enable(spectrum->GetValue());
    };
    for (auto* check : {telnet, requirePassword, commands, restrictUser, spectrum, tciSpots, reuseTci})
        check->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) { enableNetwork(); });
    enableNetwork();

    Page calls(*book, "Calls");
    calls.section("Callsign validation");
    auto* validation = calls.choice("Validation level", {"Minimal", "Normal", "Aggressive", "Paranoid"},
                                    static_cast<int>(s.calls.level));
    auto* database = new wxFilePickerCtrl(calls.parent(), wxID_ANY, wxString(s.calls.masterFile),
        "Choose a callsign database", "Callsign lists (*.dta;*.scp;*.txt)|*.dta;*.scp;*.txt|All files|*.*",
        wxDefaultPosition, wxDefaultSize, wxFLP_OPEN | wxFLP_USE_TEXTCTRL);
    database->GetTextCtrl()->SetToolTip(tooltipFor("Custom callsign file"));
    calls.row("Custom callsign file", database);
    auto* contextualCq = calls.check("Infer CQ from contest exchanges", s.calls.contextualCq);
    calls.section("Super Check Partial");
    auto* scpRow = new wxBoxSizer(wxHORIZONTAL);
    auto* scpTime = new wxStaticText(calls.parent(), wxID_ANY, "");
    scpTime->SetToolTip(_("Shows when the local Super Check Partial callsign list was last downloaded."));
    auto* scpUpdate = new wxButton(calls.parent(), wxID_ANY, _("Update"));
    scpUpdate->SetToolTip(_("Download the latest Super Check Partial callsign list."));
    scpRow->Add(scpTime, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 12);
    scpRow->Add(scpUpdate, 0);
    calls.group->Add(scpRow, 0, wxEXPAND | wxALL, calls.window->FromDIP(8));
    const auto refreshScpTime = [&] {
        const wxFileName file(scpFile);
        scpTime->SetLabel(file.FileExists()
            ? wxString::Format(_("Updated %s"), file.GetModificationTime().Format("%Y-%m-%d %H:%M"))
            : wxString(_("Not downloaded")));
        calls.window->Layout();
    };
    refreshScpTime();
    scpUpdate->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
        try {
            const auto path = std::filesystem::u8path(scpFile.ToStdString(wxConvUTF8));
            FileLock lock(path.parent_path() / "SuperCheckPartial.lock");
            if (!lock.held()) throw std::runtime_error("Another instance is updating the callsign database.");
            wxProgressDialog progress(_("Super Check Partial"), _("Downloading callsigns..."), 100, &dialog,
                                      wxPD_APP_MODAL | wxPD_AUTO_HIDE);
            auto future = std::async(std::launch::async, downloadScp);
            while (future.wait_for(std::chrono::milliseconds(100)) != std::future_status::ready)
                progress.Pulse();
            const auto data = future.get();
            publishFile(path, data.data(), data.size(), [](const auto& staged) {
                if (loadMasterCalls(staged).size() < 1000)
                    throw std::runtime_error("The download did not contain a complete Super Check Partial list.");
            });
            callsUpdated();
            refreshScpTime();
        } catch (const std::exception& error) {
            wxMessageBox(wxGetTranslation(wxString::FromUTF8(error.what())), _("Super Check Partial"), wxOK | messageIcon(wxICON_WARNING), &dialog);
        }
    });
    calls.section("Callsign colors");
    auto* colors = calls.choice("Color by", {"Validation confidence", "Logger status"}, s.calls.loggerColors ? 1 : 0);
    calls.hint("Both callsign files are used for validation. Logger colors come from authorized SKIMMER/STATUS commands.");
    calls.section("Callsigns window");
    auto* hold = calls.number("Keep callsigns for (seconds)", s.calls.holdSeconds, 1, maxCallsignHoldSeconds);
    hold->SetToolTip(_("Keep a callsign in the window for this long after it was last decoded."));

    body->Add(dialog.CreateSeparatedButtonSizer(wxOK | wxCANCEL), 0, wxALL | wxEXPAND, dialog.FromDIP(10));
    if (auto* button = dialog.FindWindow(wxID_OK)) button->SetToolTip(_("Save these settings and apply them."));
    if (auto* button = dialog.FindWindow(wxID_CANCEL)) button->SetToolTip(_("Close without saving changes."));
    showReceiverMode();
    dialog.SetSizerAndFit(body);
    const auto size = dialog.GetSize();
    dialog.SetSize(wxSize(std::max(size.x, dialog.FromDIP(570)), size.y));
    dialog.CentreOnParent();
    while (dialog.ShowModal() == wxID_OK) {
        try {
            AppSettings next = s;
            next.mode = currentMode();
            next.inputName = device->GetSelection() > 0 ? device->GetStringSelection().ToStdWstring() : L"";
            next.audioSource = source ? audioSources.at(source->GetSelection()) : AudioSource::Recording;
            if (playback) next.playbackId = playbackIds.at(playback->GetSelection());
            if (application) next.playbackApplication = applicationPaths.at(application->GetSelection());
            if (isLocalMode(next.mode)) next.sampleRate = selectableRates.at(sampleRate->GetSelection());
            next.tci = {{utf8(tciHost->GetValue().Trim().Trim(false)), static_cast<unsigned short>(tciPort->GetValue())},
                        tciReceiver->GetSelection(),
                        tciAfSampleRates.at(tciAfRate->GetSelection()), tciIqSampleRates.at(tciIqRate->GetSelection())};
            if (isTciMode(next.mode) && next.tci.host.empty()) {
                book->SetSelection(0);
                throw std::runtime_error("Enter the ExpertSDR TCI server host.");
            }
            if (next.mode == ReceiverMode::SpyServer) {
                next.spyServer.host = utf8(spyHost->GetValue().Trim().Trim(false));
                next.spyServer.port = static_cast<unsigned short>(spyPort->GetValue());
                wxLongLong_t frequency = 0;
                const auto value = spyCenter->GetValue().Trim().Trim(false);
                if (next.spyServer.host.empty() || (!value.empty() &&
                    (!value.ToLongLong(&frequency) || frequency < 1 || frequency > maxSpyServerFrequency))) {
                    book->SetSelection(0);
                    throw std::runtime_error("Enter the SpyServer host and an optional center frequency in hertz.");
                }
                next.spyServer.centerHz = static_cast<std::uint32_t>(frequency);
            }
            if (next.mode == ReceiverMode::SoapySdr) {
                const auto text = [](wxTextCtrl* field) { return utf8(field->GetValue().Trim().Trim(false)); };
                wxLongLong_t frequency = 0;
                double ppm = 0;
                const auto correction = soapyPpm->GetValue().Trim().Trim(false);
                if (!soapyCenter->GetValue().Trim().Trim(false).ToLongLong(&frequency) || frequency < 1 ||
                    frequency > 100000000000LL) {
                    book->SetSelection(0);
                    throw std::runtime_error("Enter the SDR center frequency in hertz.");
                }
                if (!correction.empty() && (!correction.ToCDouble(&ppm) || !(std::abs(ppm) <= maxSoapySdrPpm))) {
                    book->SetSelection(0);
                    throw std::runtime_error("Enter an SDR frequency correction between -1000 and 1000 ppm.");
                }
                next.soapySdr = {text(soapyDevice), soapySdrSampleRates.at(soapyRate->GetSelection()), frequency,
                                 text(soapyAntenna), text(soapyGain), text(soapyOptions), ppm};
            }
            const bool console = next.mode == ReceiverMode::SdrConsole;
            if (consoleHost && consolePath) {
                next.sdrConsole.host = consoleHost->GetValue().Trim().Trim(false).ToStdWstring();
                next.sdrConsole.port = static_cast<unsigned short>(consolePort->GetValue());
                next.sdrConsole.listener = static_cast<unsigned short>(consoleListener->GetValue());
                next.sdrConsole.dllPath = consolePath->GetPath().ToStdWstring();
            }
            if (console && next.sdrConsole.host.empty()) {
                book->SetSelection(0);
                throw std::runtime_error("Enter the SDR Console Data Repeater host.");
            }
            if (isLocalMode(next.mode) && next.audioSource == AudioSource::Application && next.playbackApplication.empty()) {
                book->SetSelection(1);
                throw std::runtime_error("Select a playback application on the Audio tab.");
            }
            next.pitch = pitch->GetValue();
            next.filterBandwidth = bandwidth->GetValue();
            if (isAudioMode(next.mode) && next.filterBandwidth > 0 &&
                (next.filterBandwidth < 200 ||
                 filterBand(next).high - filterBand(next).low < 200)) {
                book->SetSelection(0);
                throw std::runtime_error("Use a bandwidth of at least 200 Hz within the audio range, or 0 for full bandwidth.");
            }
            next.lowerSideband = sideband->GetSelection() == 1;
            wxLongLong_t frequency = 0;
            const auto centerText = center->GetValue().Trim().Trim(false);
            if (!centerText.empty() && (!centerText.ToLongLong(&frequency) || frequency < 1 ||
                                       frequency > 100000000000LL)) {
                book->SetSelection(0);
                throw std::runtime_error("Enter an I/Q center frequency in hertz, up to 100 GHz, or leave it empty.");
            }
            next.centerHz = frequency;
            next.radio = readCatSettings();
            if (!isServerTuned(next.mode) &&
                (next.radio.backend == RadioBackend::Rigctld || next.radio.backend == RadioBackend::Flrig) &&
                next.radio.host.empty()) {
                book->SetSelection(2);
                throw std::runtime_error("Enter the CAT server host.");
            }
            next.misc = {region->GetSelection() + 1, limit->GetValue(), cwOnly->GetValue(),
                         adaptive->GetSelection() == 1, transitions && transitions->GetValue(), s.misc.language,
                         static_cast<DecoderEngine>(engine->GetSelection())};
            next.operatorInfo = {normalizeCall(utf8(call->GetValue())), utf8(name->GetValue().Trim().Trim(false)),
                                 utf8(qth->GetValue().Trim().Trim(false)), normalizeCall(utf8(grid->GetValue()))};
            if (!next.operatorInfo.callsign.empty() && !plausibleCall(next.operatorInfo.callsign)) {
                book->SetSelection(4);
                throw std::runtime_error("Enter a valid operator callsign or leave it empty.");
            }
            next.network = {telnet->GetValue(), requirePassword->GetValue(), cqOnly->GetValue(),
                            commands->GetValue(), restrictUser->GetValue(), telnetPort->GetValue(),
                            utf8(address->GetValue().Trim().Trim(false)), utf8(password->GetValue()),
                            normalizeCall(utf8(commandUser->GetValue())), spectrum->GetValue(),
                            utf8(sourceName->GetValue().Trim().Trim(false)),
                            utf8(destination->GetValue().Trim().Trim(false)), udpPort->GetValue(), tciSpots->GetValue(),
                            reuseTci->GetValue(), readSpotEndpoint()};
            if (next.network.tciSpots && !next.network.reuseTciForSpots && next.network.tciSpotEndpoint.host.empty()) {
                book->SetSelection(book->FindPage(net.window));
                spotHost->SetFocus();
                throw std::runtime_error("Enter the TCI spot server host.");
            }
            next.calls = {static_cast<ValidationLevel>(validation->GetSelection()),
                          database->GetPath().ToStdWstring(), colors->GetSelection() == 1, hold->GetValue(),
                          contextualCq->GetValue()};
            apply(std::move(next));
            return;
        } catch (const std::exception& e) {
            wxMessageBox(wxGetTranslation(wxString::FromUTF8(e.what())), _("Settings"), wxOK | messageIcon(wxICON_WARNING), &dialog);
        }
    }
}
