# Morse Skimmer

Morse Skimmer decodes several amateur-radio CW signals at once from receiver
audio or SDR I/Q. Click a trace on the waterfall to read that signal's text.
Decoded callsigns appear on the bandmap and can be sent to a logger as DX spots.
[vail](https://github.com/TheRealKamisama/vail-decoder) is the default decoder,
including on upgrade. To use [libmorsedec](https://github.com/goodspeed34/libmorsedec),
select it under **View → Settings → Misc → Decoder engine**. vail takes more processor time,
about two threads for 96 kHz of I/Q.

## Install

- **Windows x64** — Run the installer from [GitHub Releases](https://github.com/goodspeed34/morseskimmer/releases/latest).
  See [Windows build instructions](#windows) to build the executable from source.
- **Linux x86-64** — Build an AppImage with Docker.
  [AppImage build guide](APPIMAGE.md)
- **macOS 15 or later** — Download the `arm64` ZIP for Apple Silicon or
  `x86_64` ZIP for Intel from [GitHub Releases](https://github.com/goodspeed34/morseskimmer/releases/latest).
  Extract the ZIP and move **Morse Skimmer.app** to Applications. The apps
  are ad hoc signed and have no Apple notarization.

See the [changelog](CHANGELOG.md) for release notes.

## First decode

1. Open **View → Settings → Radio**. Select **3 kHz radio** for mono
   receiver audio or **SDR I/Q (IF)** for stereo I/Q (left = I, right = Q).
2. On the **Audio** tab, choose the input and match its sample rate. On
   Windows and Linux, you can also capture desktop playback.
3. Press **F2** to start the receiver. Click a signal on the waterfall or
   bandmap to open its transcript. **F3** opens the band scope and **F4**
   opens the callsign list.

Shift-click the waterfall to pin the transcript to a frequency through gaps
between transmissions. With radio control configured, **Follow VFO** tracks
the dial and **QSY** tunes to the selected signal.

The waterfall adjusts its colors to the noise floor by default. Clear
**Auto level** under **View → Waterfall Settings** to use a fixed scale.
Use **View → Transcript Text Size** to change the size of decoded text.

### Live statistics

Click **Stats** on the toolbar or press **F5** to open the statistics window.
It shows current and peak decoder, callsign, CQ station and Telnet user
counts. Each validated callsign counts once across the current decoder
channels, even if it appears on several frequencies. The CQ count includes
calls marked by contest CQ detection when enabled.

CPU is this instance's share of total CPU capacity. RAM is its resident
memory in MiB. Both are sampled once a second. The window also shows
the lowest and highest SNR and CW speed observed during the session.
An em dash means a measurement is unavailable.

The **DX Cluster** tab tracks the built-in Telnet server. **Receiving spots**
counts logged-in users who have live spots enabled. **DX spots/min** is
the number published in the last 60 seconds, with the highest such count
shown as the peak. The overview also shows this rate.

Each spot added to `SH/DX` history counts once, even with no subscribers.
CQ spots are a subset of published spots. The activity table compares the
last 60 seconds with the session totals for published spots, duplicates,
non-CQ calls filtered by CQ-only mode, spots skipped for a missing operator
callsign or RF frequency, and valid history requests. History requests
never count as new spots. The tab also shows the current history and
five-minute cache sizes, and the last published call, frequency and UTC time.

The session starts when the configuration opens. Closing Stats or stopping
reception preserves the peaks. **Reset Decode Session** restarts the timer
and clears the recorded peaks, signal ranges and cluster totals. Logged-in
clients retain their spot preferences.

### Contest CQ detection

**View → Settings → Calls → Infer CQ from contest exchanges** is off by
default. Enable it to mark a station as CQ on the bandmap and in spots when it
repeatedly identifies itself on the same decoder channel. For example,
after `JH1FNU 5NN A8` → `TU RM9I` → `9A4NA 5NN A8` → `TU RM9I`, the
skimmer marks `RM9I`. The other two stations received signal reports.

The skimmer looks for two matching, clearly decoded transmissions within
32 words. It accepts `TU`, `TNX` or `TKS` followed by a callsign, and contest
announcements ending in `TEST` such as `RM9I TEST`. Two thank-yous need
evidence of another contact between them. A conflicting identification or
32 words without fresh evidence lets the inference expire. Callsign
validation still applies. Explicit calls such as `CQ WWA W1AW` work with
the option on or off.

## Configurations and multiple receivers

Use **Configurations** on the menu bar to keep separate settings for each
receiver or band. The dot marks the current configuration. The main window,
Band Scope, Callsigns and Stats show its name in their titles.

1. Choose **Configurations → Default → Clone** and name the copy, for
   example `RX2 - 20m`. **New Configuration** starts with factory settings.
2. Choose **Configurations → RX2 - 20m → Open in New Window** to keep the
   first receiver running. **Switch To** loads the configuration in the
   current window and asks before stopping an active receiver.
3. Check **View → Settings** before pressing **F2**. Select a different
   receiver, audio device or server as needed. Each instance has independent
   controls. Tuning the same physical radio from two windows can affect both.
4. To open several windows at once, use **Manage Configurations**, check
   the configurations and click **Open Selected**. Each runs independently
   and starts with reception stopped.

Launching without arguments opens the default configuration, or the manager
if the default is in use. You can also select a configuration in a terminal
or shortcut.

```sh
MorseSkimmer --config "RX2 - 20m"
MorseSkimmer -c RX1
MorseSkimmer --profiles
```

`--profile` also accepts a configuration name. Use `MorseSkimmer.exe` on
Windows, the AppImage path on Linux, or the following command on macOS.

```sh
open -n -a "Morse Skimmer" --args --config RX1
```

An unknown name prompts you to create it. Only one process may use a
configuration at a time. Close older releases before using this version
with the same settings directory.

**Clone** and **Clone From** copy saved settings including receiver, CAT,
operator and display preferences. The copy gets its own window positions
and local Telnet and SDR Console listener ports. Telnet, remote commands,
spectrum output and TCI spots are disabled and the Telnet password is
cleared. Check the assigned ports before connecting a logger. **Clone From**
overwrites the selected configuration with settings from another one.
**Reset** restores factory settings. The default configuration can be
renamed and remains the default. It cannot be deleted.

Existing settings stay in `settings.ini`. Additional configurations live
under `profiles/` next to it. Linux uses `$XDG_CONFIG_HOME/morseskimmer`
(default `~/.config/morseskimmer`). The Super Check Partial database and
default `Master.dta` are shared. Deleting a configuration leaves callsign
files untouched.

## Radios and loggers

- **Airspy SpyServer** — Select **SpyServer** on the **Radio** tab and enter
  the server host and port (default `5555`). Leave the center frequency blank
  to use the server's current I/Q center. Morse Skimmer selects an available
  stream rate up to 384 kHz. **Tune** and **QSY** use the server's tuning range.
- **SoapySDR** — In builds that include it, select **SoapySDR** on the **Radio**
  tab to receive from an RTL-SDR, SDRplay, Airspy or other SDR with a SoapySDR
  driver. Click **Find...** to choose the device, or leave it blank for the first
  one, then set the center frequency. **Tune** and **QSY** tune the SDR. Leave
  the gain blank for automatic gain. SDRplay takes gain reductions, such as
  `IFGR=40, RFGR=4`, where larger numbers mean less gain. Only one window can
  usually use a device at a time.
- **ExpertSDR / SunSDR2** — Enable TCI in ExpertSDR and start RX1 or RX2.
  Choose **TCI AF** or **TCI IQ** on the **Radio** tab and select the same
  receiver. The default TCI endpoint is `127.0.0.1:40001`.
- **SDR Console V3 (Windows)** — Start SDR Console's Data Repeater and select
  **SDRConsole V3** on the **Radio** tab. The default TCP endpoint is
  `127.0.0.1:50050`. Keep `MorseSkimmerSdrConsole.dll` beside the executable.
- **CAT** — Use Hamlib `rigctld`, FLrig, or OmniRig v1 (Windows) to read the
  dial and tune. N1MM Logger+ radio broadcasts can supply the receive frequency
  on Windows. For CW audio, match the pitch and sideband to your radio so
  spots land on the right RF frequency.
- **DX spots and spectrum** — Open the **Network** tab to enable the Telnet
  feed (default `127.0.0.1:7300`), send spots to a TCI panorama, or send
  spectrum data to N1MM Logger+. To send spots, set your station callsign on
  the **Operator** tab and supply the receive frequency through your radio
  connection or the center frequency setting.
  The Telnet feed sends newly validated calls and CQ upgrades. It suppresses
  repeats of the same call within 100 Hz for five minutes, even on a busy
  band. A CQ upgrade or a new decode more than 100 Hz away can go out
  immediately. After five minutes, a new decode is required for a re-spot.
  Use `SH/DX` to request up to 50 recent spots. **Reset Decode Session**
  clears this history and the five-minute duplicate filter without
  disconnecting Telnet clients. A fresh decode can then be spotted immediately.

## Build from source

You need a C++17 compiler, Python 3, Meson 0.63 or later, Ninja, wxWidgets
3.2 or later with OpenGL and networking, Cairo, PortAudio, single-precision
FFTW3, and Boost 1.74 or later. Meson fetches the pinned libmorsedec and vail
revisions on the first build. See the wrap files in [subprojects](subprojects).

### Linux and macOS

Install the libcurl development files and put `wx-config` on your PATH.
On Linux, also install the OpenGL and PulseAudio development files.
For SDRs, install the SoapySDR 0.8 development files and your device's
SoapySDR driver. Meson includes SoapySDR when it finds it. Use
`-Dsoapysdr=enabled` to require it or `-Dsoapysdr=disabled` to leave it out.
The AppImage omits SoapySDR because it does not bundle device plugins.

```sh
meson setup build --buildtype=release
meson compile -C build
meson test -C build --print-errorlogs
./build/MorseSkimmer
```

### Windows

Use the static x64 MSVC build for Windows development. Open an **x64 Native
Tools** or **Developer PowerShell** prompt with the Visual Studio C++ tools
and Windows SDK installed. Put Meson, Ninja, and `pkg-config` (pkgconf) on
`PATH`, and set `VCPKG_ROOT` to a bootstrapped standalone vcpkg checkout.

```powershell
& "$env:VCPKG_ROOT/vcpkg.exe" install --classic --triplet=x64-windows-static-release `
  --overlay-triplets=tools/vcpkg-triplets 'wxwidgets[core,sound]' 'cairo[core,freetype]' 'fftw3[avx2]' portaudio boost-beast:x64-windows
$sdk = Join-Path $env:VCPKG_ROOT 'installed/x64-windows-static-release'
$env:CC = 'cl'
$env:CXX = 'cl'
$env:BOOST_ROOT = Join-Path $env:VCPKG_ROOT 'installed/x64-windows'
$env:PKG_CONFIG_PATH = ''
$env:PKG_CONFIG_LIBDIR = Join-Path $sdk 'lib/pkgconfig'
meson setup build-windows-msvc --vsenv --buildtype=release -Dprefer_static=true -Db_vscrt=mt "-Dwx_prefix=$sdk"
meson compile -C build-windows-msvc
meson test -C build-windows-msvc --print-errorlogs
./build-windows-msvc/MorseSkimmer.exe
```

`MorseSkimmer.exe` includes the application libraries and Chinese translation.
For SDR Console V3, build the optional bridge with the Visual Studio x64 C++
MFC component and [build-sdr-console-bridge.ps1](tools/build-sdr-console-bridge.ps1).

#### MSYS2 MinGW

For an MSYS2 build, use the **MINGW64** shell.

```sh
pacman -S --needed git mingw-w64-x86_64-gcc mingw-w64-x86_64-meson \
  mingw-w64-x86_64-ninja mingw-w64-x86_64-pkgconf mingw-w64-x86_64-fftw \
  mingw-w64-x86_64-portaudio mingw-w64-x86_64-cairo \
  mingw-w64-x86_64-wxwidgets3.2-msw mingw-w64-x86_64-boost
meson setup build-windows --buildtype=release -Dprefer_static=true \
  -Dwx_prefix="$(cygpath -m "$MINGW_PREFIX")"
meson compile -C build-windows
meson test -C build-windows --print-errorlogs
./build-windows/MorseSkimmer.exe
```

The [MinGW release packaging script](tools/package-release.ps1) uses NSIS to make the
installer and also creates the portable ZIP and SHA-256 checksums.

## Bugs and patches

When reporting a decode or tuning problem, include the Morse Skimmer version,
OS, receiver mode, and sample rate. A short recording that reproduces a decode
problem is helpful. [Issue tracker](https://github.com/goodspeed34/morseskimmer/issues)

Patches are welcome. Run `meson test -C build --print-errorlogs` before
opening a pull request, using your Meson build directory.

On Linux, run `xvfb-run -a python3 tests/instances.py build` after compiling
to exercise simultaneous instances and two local TCI simulators. This
additional smoke test needs Xvfb, xauth and xwininfo. It uses a temporary
home directory and does not require a radio.

## License

Copyright © 2026 Gong BI1XJT <BI1XJT@rad1o.cn>.

Morse Skimmer is licensed under the
[GNU General Public License v3.0 or later](LICENSE).
See [third-party notices](THIRD-PARTY.md) for bundled libraries.
