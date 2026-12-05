# Morse Skimmer

Morse Skimmer is an open-source desktop CW receiver and skimmer. It
decodes multiple CW signals from 3 kHz receiver audio or SDR I/Q (IF) with
[libmorsedec v0.3.2 with decoder admission and I/Q retuning updates](https://github.com/goodspeed34/libmorsedec/tree/862645c825f3327eb3a19f5822f247d9659f70d9).
Its wxWidgets desktop interface includes an OpenGL waterfall on `wxGLCanvas`,
a separate band scope, a callsign view, and a selected-channel transcript.

## Install or run on Windows

Run the Windows x64 setup executable, or extract the portable ZIP and open
`MorseSkimmer.exe`. Both packages include the SDR Console bridge and the
Simplified Chinese translation. The Windows x64 build links its third-party
libraries into the executable and uses the OpenGL implementation provided by
the system or display driver. The PE targets Windows 7 SP1 and later. Windows 7
runtime compatibility remains unverified.

## Build the Linux AppImage

On x86-64 Linux with Docker available, run the build script from the
repository root.

```sh
tools/build-appimage-docker.sh
```

The script builds and tests Morse Skimmer in an Ubuntu 22.04 container and
writes the XZ-compressed AppImage to `dist/`. The optimized x86-64 build is
10.52 MiB. It supports ALSA recording and PulseAudio or PipeWire playback
capture. See [the AppImage build guide](APPIMAGE.md) for build options and
verification steps.

## Build and package for Windows

Use the MSYS2 **MINGW64** shell on Windows. The static wxWidgets libraries,
Cairo dependencies, libmorsedec, FFTW, and PortAudio link into one executable.

```sh
pacman -S --needed git mingw-w64-x86_64-gcc mingw-w64-x86_64-meson \
  mingw-w64-x86_64-ninja mingw-w64-x86_64-pkgconf mingw-w64-x86_64-fftw \
  mingw-w64-x86_64-portaudio mingw-w64-x86_64-cairo mingw-w64-x86_64-wxwidgets3.2-msw \
  mingw-w64-x86_64-boost mingw-w64-x86_64-nsis
meson setup build-windows --buildtype=release -Dprefer_static=true \
  -Dwx_prefix="$(cygpath -m "$MINGW_PREFIX")"
meson compile -C build-windows
meson test -C build-windows --print-errorlogs
objdump -p build-windows/MorseSkimmer.exe | grep 'DLL Name:'
```

The executable's import table should contain only Windows system DLLs.

Install Visual Studio with **Desktop development with C++** and the x64 C++
MFC component. From PowerShell in the repository root, run the following
commands. Adjust the MSYS2 path and set `$redistX64` to the
`VC\Redist\MSVC\<version>\x64` directory in the Visual Studio installation
used to build the bridge. It contains the matching `Microsoft.VC*.CRT` and
`Microsoft.VC*.MFC` directories. See
[Microsoft's MFC redistribution instructions](https://learn.microsoft.com/en-us/cpp/windows/redistributing-the-mfc-library).

```powershell
$msys = 'C:\msys64\mingw64'
$redistX64 = 'C:\path\to\Visual Studio\VC\Redist\MSVC\<version>\x64'
.\tools\build-sdr-console-bridge.ps1 -BuildDirectory build-windows
.\tools\package-release.ps1 -BuildDirectory build-windows `
    -WinpthreadsLicense "$msys\share\licenses\winpthreads\COPYING" `
    -VcRedistX64 $redistX64 -MakeNsis "$msys\bin\makensis.exe"
```

The packaging script reads the version from the executable and writes the
[NSIS](https://nsis.sourceforge.io/Docs/Chapter3.html) setup executable, portable
ZIP, and SHA-256 checksum files to `dist/`. It accepts stable versions and
release candidates such as `0.3.0-rc.1`. Setup installs for the current user
and adds a Start menu shortcut and an uninstall entry in Windows Settings.
Select **Create a desktop shortcut** on the final setup page to add one.
**Run Morse Skimmer** is checked by default on that page.
Both packages place `MorseSkimmerSdrConsole.dll` and its shared Microsoft
runtime DLLs beside the statically linked application. SDR Console supplies
`SDRRepeater.dll` through its own installation. The bridge uses the Windows
Universal CRT, which is built into Windows 10 and 11.

## Build for Linux or macOS

For Linux and macOS, provide a wxWidgets 3.2 or later SDK with OpenGL and networking enabled
and `wx-config` on `PATH`. Also install the development packages for Cairo,
FFTW3 single precision, PortAudio, libcurl, and Boost 1.74 or later (the
Beast and Asio headers, provided by `libboost-dev` on Debian and Ubuntu). Linux needs an OpenGL
development package and the PulseAudio client development package
(`libpulse-dev` on Debian and Ubuntu). macOS uses the system OpenGL framework.

```sh
meson setup build --buildtype=release
meson compile -C build
meson test -C build --print-errorlogs
./build/MorseSkimmer
```

Meson downloads libmorsedec at the commit pinned in
[`subprojects/libmorsedec.wrap`](subprojects/libmorsedec.wrap). For an offline
build, extract that revision into `subprojects/libmorsedec` before setup. Meson
then builds from that copy and never refreshes it, so delete and re-extract it
whenever the wrap revision changes.

## Use

Choose **File → Language** to use the system language, English, or Simplified
Chinese. Restart Morse Skimmer after changing the language. The release
packages include the Simplified Chinese translation.

1. Open **View → Settings** and select the receiver mode on **Radio** and the
   recording device on **Audio**.
   **3 kHz Radio** captures mono PCM and analyzes 100–3000 Hz audio tones.
   **SDR I/Q (IF)** captures stereo PCM (left is I, right is Q) and analyzes
   offsets up to half the capture sample rate on either side of the receiver
   center. Leave the center frequency blank on **Radio** to follow the radio's
   dial through **CAT**, or
   enter a fixed center frequency for RF-based features.
   Set **Sample rate** on **Audio** to match your source. The default is
   48 kHz, which covers ±24 kHz in SDR I/Q (IF).
   On Windows, **SDRConsole V3** receives I/Q and center frequency directly
   from the [SDR Console Data Repeater](https://www.sdr-radio.com/data-repeater).
   Keep `MorseSkimmerSdrConsole.dll` beside the Morse Skimmer executable.
   Morse Skimmer looks for `SDRRepeater.dll` beside the running
   `SDR Console.exe` first, then checks the registered installation and
   the default Program Files folder. To override automatic detection, select
   the DLL on the **Radio** tab. **Auto-detect** clears the override and
   shows which DLL it found.
   Start the radio and Data Repeater in SDR Console, then set
   the repeater host and TCP port in Morse Skimmer. The defaults are
   `127.0.0.1:50050` and local UDP port `50051`. To tune from Morse Skimmer,
   configure the **CAT** backend separately. Capture and the waterfall follow
   the Data Repeater's sample rate and center frequency.
   **TCI AF (SunSDR2 AF)** decodes the selected receiver’s audio from 100–3000 Hz.
   For CW, match the pitch and sideband to ExpertSDR. TCI reports the dial
   frequency and modulation for RF mapping.
   **TCI IQ (SunSDR2 IQ)** uses the actual I/Q sample rate and DDS center
   reported by ExpertSDR. When the I/Q center moves at the same sample rate,
   signals still in the decode range keep their decoders, pins, and text.
   The Tune command controls VFO A in both modes.
   Enable the TCI server in ExpertSDR and set the host, port, RX1 or RX2, and
   sample rate on **Radio**. The default endpoint is `127.0.0.1:40001`. Start
   the selected receiver in ExpertSDR before starting capture in Morse Skimmer.
   Set **Filter bandwidth** on the Radio tab to restrict the displayed and
   decoded audio range around the CW pitch. At 0 Hz pitch, the filter starts
   at the low end of the audio range. Enter 0 bandwidth for the full range.
   On Windows and Linux, choose **Desktop playback (loopback)** on **Audio**
   to capture the system mix from the default or a selected playback device.
   Linux uses PulseAudio or PipeWire with `pipewire-pulse`.
   For SDR I/Q (IF) loopback, use a stereo output carrying I on the left and Q
   on the right. The endpoint is selected each time the receiver starts.
   On Windows build 20348 or later, choose **Application playback** and select
   a running app with an open window. This captures the app and its child
   processes across playback devices. You can mute the speakers while decoding.
   Leave the app unmuted in Windows Volume Mixer so its audio reaches the capture
   stream. To silence only the SDR while leaving other apps audible, route the
   SDR to a separate virtual playback device and leave its session unmuted.
2. Select **Receiver** or press **F2** to start or stop decoding. The bandmap
   shows each decoder's status. Green means decoding, gray means paused,
   blue means locked and decoding, purple means locked and paused, and amber
   indicates acquisition. A gold ring marks the selected decoder. Click a
   marker or track to open its transcript. After the signal ends, the transcript
   keeps its text and can resume with a single active decoder within 50 Hz in
   the same decoding session. Focus the transcript to read a stable snapshot,
   and click outside it to resume following live text. Press **Esc** to close it. **F4** opens the
   callsign list.
   The Bandmap tag toggles label filtering. Its menu offers **Verified Calls**
   (according to the validation level on **Calls**), **All Calls** (up to three recent
   distinct calls per label), and **Raw Text**. **Show 599** adds a report
   badge. The red cross clears labels and restarts signal detection while
   keeping the waterfall and the open transcript available.
3. To control a radio, select a backend on the **CAT** tab and configure it as
   below. Use **Test** on that tab to read the frequency with the current
   settings before saving them. Click **Read dial** to read the dial or press **Ctrl+F** to enter a
   frequency in hertz. When a 3 kHz radio is receiving with a network output
   or CW-only decoding enabled, the app also polls CAT for the dial frequency.
   On **Radio**, set the sideband and enter the audio tone produced by a
   signal at the CAT dial frequency. Use 0 Hz pitch for USB or LSB with the
   dial at the carrier frequency. In CW mode, match the radio's pitch so a
   tone at that pitch maps to the CAT dial frequency.

   On Windows, **N1MM UDP Broadcast (read-only)** follows the receive frequency
   from [N1MM Logger+ Radio broadcasts](https://n1mmwp.hamdocs.com/appendices/external-udp-broadcasts/).
   In N1MM Logger+, open **Config → Configure Ports → Broadcast Data**, enable
   **Radio**, and set the destination to `127.0.0.1:12060` when both apps run
   on the same PC. For a different PC, use the Morse Skimmer computer's IP
   address. Match the listen port and select **Radio 1** or **Radio 2** on
   Morse Skimmer's **CAT** tab. Tune in N1MM Logger+ or on the radio.
4. Press **F3** to open the separate Band Scope window. Click the left scroll
   indicator to jump to a frequency. Right-drag the waterfall, drag the
   frequency ruler, or scroll over the bandmap to pan. Resizing changes the visible
   frequency and time range while preserving the scales. Open **View →
   Waterfall Settings** to set a fixed frequency scale in Hz per pixel or
   adjust the palette. **Commands → Blind Mode**
   pauses decoding while leaving the waterfall and scope active.

Use **View → Spectrogram**, **View → Bandmap**, and **View → Transcript**
to choose the panes you want. Hide the spectrogram and bandmap to give the
transcript the full main content area.
Use **View → Toolbar** to show or hide the main toolbar.

To follow a frequency through a CW exchange, open a signal transcript and click
**Pin frequency**, or Shift-click the desired frequency in the waterfall or
Band Scope. A regular click in either view selects a nearby decoded signal.
The transcript stays open during quiet gaps and can follow an unambiguous
reply within 50 Hz of the pin. Click **Unpin frequency** to stop following
while keeping the collected text visible.
Click **Follow VFO** to move the transcript to the radio's dial frequency as
you tune. In both TCI modes it follows VFO A, including I/Q tuning with a
fixed DDS center. With other receiver modes it uses the configured CAT
backend. Moving the VFO starts the transcript at the new frequency and
centers the waterfall and Band Scope on it within the receiver's coverage.
With radio control available, click **QSY** in the transcript header or select
a row in **Callsigns** and click **QSY** to tune to that frequency.
The Callsigns window keeps each callsign at its last heard frequency for
60 seconds after its most recent decode. Set **Keep callsigns for (seconds)**
on the **Calls** tab to change the timeout.

See the [CW Skimmer comparison](AUDIT.md) for the supported workflows and
remaining compatibility gaps.

| Backend | Setup |
| --- | --- |
| [Hamlib rigctld](https://hamlib.sourceforge.net/html/rigctld.1.html) | Start `rigctld` with your radio settings and enter its host and port. The default is `127.0.0.1:4532`. |
| [FLrig](https://www.w1hkj.org/files/flrig/flrig-help.pdf) | Enable FLrig's XML-RPC server and enter its host and port. The default is `127.0.0.1:12345`. |
| [Afreet OmniRig](https://dxatlas.com/OmniRIG/) | Windows only. Install and configure OmniRig v1, then choose Rig 1 or Rig 2. Tune uses OmniRig's simplex operation, which switches the radio out of split mode. |

### Try TCI with the mock server

Build and run the loopback mock, then start either TCI mode with the default
host and port. The mock streams a 700 Hz AF tone or a −1800 Hz I/Q tone and
prints the commands it receives.

```sh
meson compile -C build test-tci
./build/test-tci --serve
```

Pass a port after `--serve` to use a different endpoint. Run
`meson test -C build tci --print-errorlogs` to verify both streams, sample
format and rate handling, tuning, and stream shutdown.

## Settings

On Linux, settings live in `${XDG_CONFIG_HOME:-~/.config}/morseskimmer/settings.ini`
and callsign databases live in `${XDG_DATA_HOME:-~/.local/share}/morseskimmer/`.
**Help → Data Folder** opens the callsign directory. On launch, Morse Skimmer
copies legacy settings and callsign databases from `~/.Morse Skimmer` when
their corresponding XDG files are missing.

| Tab | Options |
| --- | --- |
| **Audio** | Choose a recording input or a desktop playback output on Windows and Linux. Supported Windows builds also offer per-application playback capture. On macOS, select a virtual loopback input if your audio system provides one. |
| **Operator** | Station callsign, first name, QTH, and grid locator. The Telnet greeting uses this identity. The station callsign identifies published DX spots. |
| **Network** | Enable the Telnet cluster on port 7300 by default. Configure the listen address, password, CQ-only filtering, and permission to use SKIMMER commands. The default listen address is `127.0.0.1`. Spectrum output sends [N1MM Logger+ XML](https://n1mmwp.hamdocs.com/appendices/external-udp-broadcasts/?hilite=radioinfo) to the configured IPv4 destination and port, defaulting to `127.0.0.1:13064`. Both services are initially disabled. |
| **Calls** | Set Minimal, Normal, Aggressive, or Paranoid validation. Minimal uses one clear copy, Normal uses a database match or two clear copies, Aggressive uses a database match or three clear copies, and Paranoid requires a match and two clear copies. Update the separate Super Check Partial list using the Update button. You can also supply a custom `.dta`, `.scp`, or plain-text callsign list. An empty custom path looks for `Master.dta` in the data folder. Choose colors from validation confidence or logger status. |
| **Misc** | Choose a fixed or CPU-based decoder budget with a configurable cap, select an IARU regional CW plan, and optionally restrict decoding to the marked segments. On Windows, the animation setting applies to Morse Skimmer windows. |

Enable **Send spots directly over TCI** under **Network** to show validated CW
callsigns on a TCI panorama. **Use receiver's TCI connection** is checked by
default and uses the active TCI AF or I/Q connection. Clear it to enter a
separate host and port. A separate endpoint can also receive spots decoded
from another receiver mode when the RF frequency is known. **Test connection**
checks that the selected host responds over TCI. Direct spotting honors
**Send only CQ spots** and works with the Telnet server disabled.

The local feed uses [Telnet](https://www.rfc-editor.org/rfc/rfc854.html)
and the [CW Skimmer DX cluster format](https://www.dxatlas.com/cwskimmer/Files/CwSkimmer.pdf#page=73).
It supports callsign login, optional password, fixed-column `DX de` spots
with UTC timestamps, `SH/DX` history, and `BYE`. Use `SH/DX` to list all retained
spots or `SH/DX <count>` to limit the result. Use `SET/DX` or `SET/NODX`
to control live delivery in the current session. Authorized logger commands include `SKIMMER/START`,
`SKIMMER/STOP`, `SKIMMER/SETT`, `SKIMMER/STATUS`, `SKIMMER/LO_FREQ` for
the SDR I/Q (IF) center frequency, and `SKIMMER/QSY` for TCI, rigctld, or FLrig.
In TCI mode, QSY tunes VFO A. In SDRConsole V3 mode, QSY uses the configured
CAT backend and the waterfall follows the Data Repeater center. OmniRig tuning
uses the confirmation in the desktop app. Telnet uses unencrypted
connections and its password is stored locally with the settings.

The CW ruler stripe and decode filter use primary CW receive segments based on
the [Region 1](https://www.iaru-r1.org/wp-content/uploads/2021/06/hf_r1_bandplan.pdf),
[Region 2](https://www.iaru-r2.org/wp-content/uploads/2020/02/IARU-Region-2-Band-plan.pdf),
and [Region 3](https://www.iaru-r3.org/wp-content/uploads/2025/01/R3-004-Band-Plans-IARU-Region-3.pdf)
band plans. With CW-only decoding enabled, the waterfall remains live while the
RF frequency is unknown or outside the preset.

## Version and license

The project follows [Semantic Versioning](https://semver.org/) with Git tags
named `vMAJOR.MINOR.PATCH` for stable releases. The version in `meson.build` also supplies the About
dialog and Windows executable metadata.

The [icon generator](tools/render_icons.py) uses only the Python standard library.
Run it after changing the Windows executable icon. The native toolbar icons are
drawn by the program.

Copyright © 2026 Gong BI1XJT <BI1XJT@rad1o.cn>.
Licensed under the [GNU General Public License v3.0 or later](LICENSE).
