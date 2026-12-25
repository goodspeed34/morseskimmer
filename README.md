# Morse Skimmer

Morse Skimmer decodes several amateur-radio CW signals at once from receiver
audio or SDR I/Q. Click a trace on the waterfall to read that signal's text.
Decoded callsigns appear on the bandmap and can be sent to a logger as DX spots.
[vail](https://github.com/TheRealKamisama/vail-decoder) is the default decoder,
including on upgrade. To use [libmorsedec](https://github.com/goodspeed34/libmorsedec),
select it under **View → Settings → Misc → Decoder engine**. vail takes more processor time,
about two threads for 96 kHz of I/Q.

## Install

- **Windows x64** — Run the installer or extract the portable ZIP and open
  `MorseSkimmer.exe`. See [Windows build instructions](#windows) to build
  the executable from source.
- **Linux x86-64** — Build an AppImage with Docker.
  [AppImage build guide](APPIMAGE.md)
- **macOS** — Build from source using the instructions below.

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

## Radios and loggers

- **Airspy SpyServer** — Select **SpyServer** on the **Radio** tab and enter
  the server host and port (default `5555`). Leave the center frequency blank
  to use the server's current I/Q center. Morse Skimmer selects an available
  stream rate up to 384 kHz. **Tune** and **QSY** use the server's tuning range.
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

## Build from source

You need a C++17 compiler, Python 3, Meson 0.63 or later, Ninja, wxWidgets
3.2 or later with OpenGL and networking, Cairo, PortAudio, single-precision
FFTW3, and Boost 1.74 or later. Meson fetches the pinned libmorsedec and vail
revisions on the first build. See the wrap files in [subprojects](subprojects).

### Linux and macOS

Install the libcurl development files and put `wx-config` on your PATH.
On Linux, also install the OpenGL and PulseAudio development files.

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

## License

Copyright © 2026 Gong BI1XJT <BI1XJT@rad1o.cn>.

Morse Skimmer is licensed under the
[GNU General Public License v3.0 or later](LICENSE).
See [third-party notices](THIRD-PARTY.md) for bundled libraries.
