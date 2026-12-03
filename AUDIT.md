# CW Skimmer feature audit

Audited December 2, 2026 against the CW Skimmer 2.1 product page, manual, and the
supplied desktop screenshots. The two receiver modes under audit are 3 kHz
sound-card audio and SoftRock sound-card I/Q.
[Product feature list](https://www.dxatlas.com/CwSkimmer/) ·
[User manual](https://www.dxatlas.com/CwSkimmer/Files/CwSkimmer.pdf)

## Core advertised features

| Capability | Morse Skimmer behavior and gap |
| --- | --- |
| Sensitive CW decoding | libmorsedec v0.3.2 supplies the decoder and word model. Generated signals exercise both capture formats. Relative sensitivity on weak, crowded, or fading signals needs a common recording corpus and an A/B benchmark. |
| Simultaneous decoding across the receiver passband | Configurable capacity over 100–3000 Hz for mono or ±12 kHz at 48 kHz for I/Q. The release build uses serial libmorsedec processing. The adaptive setting estimates the initial budget from logical CPU count. Real-time CPU-load adaptation and throughput parity remain open. |
| Fast waterfall readable as Morse | The wxGLCanvas OpenGL history advances every 512 samples at 48 kHz, about 10.7 ms per column. An overlapping Hann window controls frequency resolution. The viewport uses 8 Hz per logical pixel for mono and 32 Hz for I/Q. Resize shows a larger or smaller viewport, and the ruler and wheel pan it. Visual readability at different keying speeds still needs A/B measurement. |
| Callsign extraction and trace labels | Markers, traces, and annotations share the same frequency transform. The Calls page provides four validation levels, a Super Check Partial database, and validation or logger colors. The validation uses libmorsedec tokens, clear repetitions, and database matches. A separate Watch List and ITU prefix database remain open. |
| Spots via a Telnet cluster server | Configurable IPv4 listener, callsign login, optional password, validated live spots, CQ filter, in-memory history, selection announcements, and restricted SKIMMER commands. OmniRig tuning requires local confirmation. |
| DSP processor and audio monitoring | Missing the playback chain, adjustable CW filter, AGC, noise blanker, anti-click processing, and related controls. The decoder has its own signal processing, and the display has a separate FFT. |
| I/Q recorder and player | Missing. The app processes live PCM/IQ input, with no recording, replay, looping, or WAV metadata UI. |

## Operating workflows

| Workflow | Morse Skimmer behavior and gap |
| --- | --- |
| Band Scope | Independent fixed-size tool window with live spectrum and selected frequency marker. Opening it leaves the main plot geometry unchanged. |
| Callsign List | Separate list of classified calls from current decoder channels, with selection of the corresponding trace. UTC timestamps, one row per station, frequency/call/time sorting, aging, on-disk restoration, and RF tuning from the list are missing. |
| Waterfall controls and scaling | Live brightness, contrast, gamma, and color/monochrome. The ruler uses relative audio or IF frequency and marks the regional CW segment when RF is known. An absolute ruler and oscillator calibration remain open. |
| Tuning and radio control | Explicit dial reads and numeric tuning via OmniRig v1, rigctld, or FLrig. For 3 kHz audio, CAT polling supplies RF for network output and CW filtering, with configured sideband and pitch. SoftRock RF mapping uses a specified I/Q center, and oscillator control is external. Click-to-CAT tuning remains open. |
| Blind operation | Pauses the CW decoder and clears decoder labels while spectrum and waterfall processing continue. |
| Logger and network integrations | Station identity feeds Telnet greetings and spot headers. Optional N1MM Logger+ spectrum packets carry RF bounds. Authorized logger commands can set callsign status colors. Direct integration tests with third-party logger applications remain open. |
| Receiver setup | 48 kHz PortAudio mono and stereo I/Q inputs. I/Q balance calibration and higher sound-card rates are gaps for the supported receiver modes. |
| Platform and packaging | Native wxWidgets front end and portable builds for Windows, Linux, and macOS, with Windows-only OmniRig. The MinGW PE targets Windows 7 SP1 and later. Physical capture devices, OmniRig with a real rig, and Windows 7 still require direct testing. |

## Verification

- The bandmap test exercises frequency mapping in both modes, the painted
  waterfall at two window sizes, history wraparound, and marker alignment.
- Existing libmorsedec tests cover decoder patterns, the WFST, graph generation,
  and the parallel interface. Generated CW fixtures cover mono and positive
  and negative I/Q offsets. Loopback tests cover rigctld and FLrig dial reads
  and tuning.
- The native-window check opens and closes Band Scope and Callsigns and verifies
  that the main transcript starts collapsed.
- A Windows smoke test opened all seven native Settings tabs. A local fixture
  verified settings save and reload, Master.dta validation, USB and LSB CW
  filters, Telnet login and command restrictions, CQ spot filtering and history,
  and the UDP spectrum packet's frequency bounds and bin order.
- Local wire tests verified Telnet negotiation with fragmented input, CR LF
  and CR NUL line endings, and fixed-column DX spots. PuTTY Plink verified
  open and password-protected logins, live spots, history, and normal logout.
  An isolated app instance verified SKIMMER commands against its receiver
  settings over the same protocol.
