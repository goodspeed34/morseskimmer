# Changelog

## Unreleased

- Reduced the Linux x86-64 AppImage from 20.94 MiB to 10.52 MiB by rebuilding
  dependencies, removing unused modules, and switching to XZ compression.
  Removed JACK from the AppImage and verified ALSA recording and PulseAudio
  and PipeWire loopback capture.

- Added native Radio, Audio, CAT, Misc, Operator, Network, and Calls settings
  tabs with saved settings. Added Telnet DX spots and logger commands, UDP
  spectrum output, callsign database validation, and regional CW filtering.
- Matched the CW Skimmer live DX spot columns and CQ/DE markers. Improved
  Telnet negotiation, password entry, keepalives, and cluster client commands.

- Ported the interface to wxWidgets native menus, toolbar, dialogs, and text
  controls. OpenGL renders the waterfall through wxGLCanvas. Cairo draws its
  labels and markers, the scope, and the toolbar icons.
- PortAudio delivers 512-frame blocks to the receiver. The Windows x64
  executable links third-party libraries statically.
- Color-coded the live decoder states and kept transcripts open after a signal
  ends. Focusing the transcript holds a stable snapshot for reading or copying.

- Replaced the decoded-text table with a bandmap aligned to the waterfall.
  Callsign labels appear after a confirmed decode, and the transcript opens on
  selection.
- Preserved frequency and time scales during resize. Added frequency-ruler
  dragging and mouse-wheel panning, a denser waterfall update cadence, and a teal palette.
- Moved Band Scope and Callsigns into independent tool windows. Blind Mode now
  stops decoding while leaving the signal displays live.
- Compared the implementation against the CW Skimmer product page and manual
  in [AUDIT.md](AUDIT.md).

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
