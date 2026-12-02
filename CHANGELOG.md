# Changelog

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
