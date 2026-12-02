# Morse Skimmer

Morse Skimmer is an open-source Windows desktop CW receiver and skimmer. It
decodes multiple CW signals from 3 kHz receiver audio or SoftRock I/Q with
[LibMorse v0.3.2](https://github.com/goodspeed34/libmorsedec/tree/v0.3.2).
Its native Windows interface includes a scrolling waterfall, band scope,
decoded channel list, callsign view, and selected-channel transcript.

## Run the portable release

Extract the Windows x64 ZIP and open `MorseSkimmer.exe` from the extracted folder.
The two runtime DLLs need to stay beside the executable. The build targets
Windows 7 SP1 and later. See [release notes](CHANGELOG.md) for the tested
configurations.

## Build

The compatibility target is 64-bit Windows 7 SP1 and later. Build on a supported
development host using the MSYS2 **MINGW64** shell with the MSVCRT toolchain.
Use Windows 7-compatible builds of the runtime dependencies for Windows 7
deployment. Windows 7 runtime compatibility still needs testing.

```sh
pacman -S --needed git mingw-w64-x86_64-gcc mingw-w64-x86_64-meson \
  mingw-w64-x86_64-ninja mingw-w64-x86_64-pkgconf mingw-w64-x86_64-fftw
meson setup build --buildtype=release
meson compile -C build MorseSkimmer
./build/MorseSkimmer.exe
```

Meson downloads LibMorse at the commit pinned in
[`subprojects/libmorsedec.wrap`](subprojects/libmorsedec.wrap). For an offline
build, extract that revision into `subprojects/libmorsedec` before setup.
The executable links LibMorse statically and requires the single-precision FFTW
runtime. Keep `libfftw3f-3.dll` and `libwinpthread-1.dll` beside the
MINGW64 executable or on its `PATH`.

## Use

1. Open **View → Radio and Audio Settings** and select the receiver mode and
   recording device.
   **3 kHz Radio** captures 48 kHz mono PCM and analyzes 200–3000 Hz audio tones.
   **SoftRock (stereo I/Q)** captures 48 kHz stereo PCM (left is I, right is Q)
   and analyzes offsets from −12 to +12 kHz around the receiver center. Use a
   stereo recording input and set the SoftRock oscillator externally.
2. Select **Receiver** or press **F2** to start or stop decoding. Select a row or
   click near a track in the waterfall to view its transcript. Press **F4** to
   filter the list to channels with callsigns identified by LibMorse.
3. To control a radio, select a backend in **Radio and Audio Settings** and
   configure it as below. Click **RX Dial** to read the dial or press **Ctrl+F**
   to enter a frequency in hertz.
4. Press **F3** to show or hide the band scope. Open **View → Waterfall
   Settings** to preview changes to brightness, contrast, gamma, and the palette.

| Backend | Setup |
| --- | --- |
| [Hamlib rigctld](https://hamlib.sourceforge.net/html/rigctld.1.html) | Start `rigctld` with your radio settings and enter its host and port. The default is `127.0.0.1:4532`. |
| [FLrig](https://www.w1hkj.org/files/flrig/flrig-help.pdf) | Enable FLrig's XML-RPC server and enter its host and port. The default is `127.0.0.1:12345`. |
| [Afreet OmniRig](https://dxatlas.com/OmniRIG/) | Install and configure OmniRig v1, then choose Rig 1 or Rig 2. Tune uses OmniRig's simplex operation, which switches the radio out of split mode. |

The initial version supports 3 kHz radio and SoftRock sound-card input and
explicit CAT reads and tuning. Automatic dial tracking and spot export are
outside the initial version.

## Version and license

The project follows [Semantic Versioning](https://semver.org/) with Git tags
named `vMAJOR.MINOR.PATCH`. The version in `meson.build` also supplies the About
dialog and Windows executable metadata.

The [icon generator](tools/render_icons.py) uses only the Python standard library.
Run it after changing the glyph artwork. To package a build, copy the matching
runtime DLLs beside the executable and run
`tools/package-release.ps1 -BuildDirectory build -WinpthreadsLicense <path-to-COPYING>`.

Copyright © 2026 Gong BI1XJT <BI1XJT@rad1o.cn>.
Licensed under the [GNU General Public License v3.0 or later](LICENSE).
