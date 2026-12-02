# Third-party components

- [LibMorse v0.3.2](https://github.com/goodspeed34/libmorsedec/tree/c021674a4a6804e0aa8c3d55ca031375630db808)
  is linked statically under GPL-3.0-or-later. LibMorse incorporates MIT-licensed
  SIMDe headers. The pinned source tree contains both notices.
- [FFTW](https://www.fftw.org/) supplies `libfftw3f-3.dll` under GPL-2.0-or-later.
  The portable release uses the [MSYS2 MINGW64 FFTW 3.3.11-2 package](https://packages.msys2.org/packages/mingw-w64-x86_64-fftw).
- [MinGW-w64 winpthreads](https://www.mingw-w64.org/) supplies
  `libwinpthread-1.dll`. The portable release uses the MSYS2 MINGW64 build
  14.0.0.r92.g818fa6510-1. Its notice is included as `WINPTHREADS-COPYING`.
- OmniRig, Hamlib rigctld, and FLrig run separately.
