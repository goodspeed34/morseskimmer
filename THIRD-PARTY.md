# Third-party components

- [libmorsedec v0.3.2 with decoder admission and I/Q retuning updates](https://github.com/goodspeed34/libmorsedec/tree/862645c825f3327eb3a19f5822f247d9659f70d9)
  is linked statically under GPL-3.0-or-later. libmorsedec incorporates MIT-licensed
  SIMDe headers. The pinned source tree contains both notices.
- [vail 1.0.0](https://github.com/TheRealKamisama/vail-decoder/tree/b3b498054f4ea988b0c994cffc5a8023105f7818)
  is linked statically under GPL-3.0-or-later. The pinned source tree contains its license.
- [FFTW](https://www.fftw.org/) is used for single-precision FFTs under
  GPL-2.0-or-later. [FFTW MSYS2 source and packaging](https://packages.msys2.org/packages/mingw-w64-x86_64-fftw)
- [wxWidgets](https://www.wxwidgets.org/) supplies native widgets and the
  OpenGL window under the wxWindows Library Licence.
  [wxWidgets MSYS2 source and packaging](https://packages.msys2.org/base/mingw-w64-wxwidgets3.2)
- [Cairo](https://www.cairographics.org/) supplies 2D labels, icons, and scope
  rendering. [Cairo MSYS2 source and packaging](https://packages.msys2.org/base/mingw-w64-cairo)
- [PortAudio](https://www.portaudio.com/) supplies audio capture under its
  permissive license. [PortAudio MSYS2 source and packaging](https://packages.msys2.org/base/mingw-w64-portaudio)
- [Boost.Beast and Boost.Asio](https://www.boost.org/) provide the TCI WebSocket
  transport under the [Boost Software License 1.0](https://www.boost.org/LICENSE_1_0.txt).
- [SoapySDR](https://github.com/pothosware/SoapySDR) optionally provides access to
  SDR hardware under the Boost Software License 1.0. Its device drivers are
  separate plugins with their own licenses.
- [MinGW-w64 winpthreads](https://www.mingw-w64.org/) supplies the threading
  runtime in MinGW builds. Its notice is included in MinGW packages as
  `WINPTHREADS-COPYING`.
- The SDR Console bridge uses the Microsoft Visual C++ and MFC runtime DLLs
  included beside the bridge in Windows packages. SDR Console supplies the
  SDR Repeater DLL separately.
- OmniRig, Hamlib rigctld, and FLrig run separately.
