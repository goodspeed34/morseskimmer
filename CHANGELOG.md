# Changelog

## 0.6.0

- Fixed the waterfall stopping at 1,024 columns in wide or maximized windows.
- Sped up waterfall resizing, tuning and color adjustments on large displays.
- Updated Vail to focus decoding on the selected passband and share processing
  time across I/Q slices. Fewer decoder workers compete with the interface.
- Reduced CPU use when converting high SoapySDR input rates to narrower
  receiver bandwidths.
- Added native reception from SDRs through SoapySDR in source builds, with
  tuning, gain, antenna, frequency correction and driver settings.

## 0.5.0

- Open **Stats** from the toolbar or press **F5** to see CPU and memory
  usage, active decoders, unique callsigns, CQ stations and session peaks.
  The window also shows the observed SNR and CW speed ranges.
- The **DX Cluster** tab shows connected users, spot rates, filtering,
  cache sizes and history requests. **Reset Decode Session** clears the
  statistics, spot history and duplicate cache while keeping clients connected.
- Fixed stale DX spot rebroadcasts and separated duplicate filtering from
  Telnet history.
- Improved decoding and interface responsiveness on busy bands, including
  waterfall panning and updates to the callsign list. The transcript now
  shows SNR when available.

- Added optional contest CQ detection under **Settings → Calls**. It uses
  repeated station IDs in exchanges and is off by default. Explicit CQ
  calls now also recognize the WWA qualifier.
- Added the Configurations menu and manager. Switch between saved setups
  or run multiple receivers in independent windows with separate settings,
  listener ports and window layouts. Use `--config NAME` or `--profiles`
  to select a setup or open the manager.
- Protected configuration writes and shared callsign updates across
  instances. Telnet startup errors now identify the address and port.

## 0.4.0

- Added native SpyServer input and automatic waterfall level adjustment.
- Added transcript text sizing and absolute RF frequencies in Band Scope.
- Improved recognition of directed CQ and repeated-V calls.

- Made vail the default CW decoder for new installations and upgrades. It
  detects weak signals and uses about two CPU threads for 96 kHz of I/Q.
  To switch back to libmorsedec, choose it under **Settings → Misc →
  Decoder engine**. Morse Skimmer remembers this choice.

## 0.3.0

- Ported the desktop interface to wxWidgets with an OpenGL waterfall, a
  bandmap, separate Band Scope and Callsigns windows, and Simplified Chinese
  menus and dialogs.
- Added SDR Console V3 capture on Windows, ExpertSDR TCI AF and I/Q capture,
  and desktop playback capture on Windows and Linux. Added per-application
  playback capture on supported Windows builds.
- Added callsign validation, a Telnet DX cluster feed, direct TCI spots,
  N1MM Logger+ UDP spectrum output, and regional CW band filtering. Windows
  can also read the dial from N1MM Logger+ radio broadcasts.
- Added transcript pinning, VFO following, and QSY. Transcripts keep their
  text after a signal ends and can resume when a single nearby decoder appears.
  I/Q retuning preserves decoders that stay in range.
- Added waterfall palettes and frequency scaling. Fixed CW pitch and RF
  frequency mapping, and matched the I/Q span to the capture sample rate.
- Added a Windows x64 installer alongside the portable ZIP and an x86-64
  Linux AppImage build with ALSA, PulseAudio, and PipeWire audio support.

## 0.2.0 · 2026-12-02

First portable Windows release.

- Added original application and toolbar icons, a receiver control strip,
  segmented status bar, and a dedicated receive dial display.
- Rendered the waterfall and band scope with GDI+. Added live waterfall controls
  for brightness, contrast, gamma, and the color palette.
- Added waterfall channel selection, a callsign filter, and keyboard shortcuts
  for receiver, scope, callsign view, and tuning.
- Kept 3 kHz mono and SoftRock stereo I/Q capture, with OmniRig, rigctld, and FLrig CAT.

The Windows x64 build was exercised on the development host. Generated CW was
decoded in mono and at positive and negative I/Q offsets. Rigctld and FLrig
frequency commands were checked against local simulators. Windows 7 runtime
behavior and live radio hardware, including OmniRig, still need verification.
