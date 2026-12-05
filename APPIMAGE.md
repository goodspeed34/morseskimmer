# Build the Linux AppImage

Use an x86-64 Linux host with Docker and access to the Docker daemon. Run the
build script from the repository root.

```sh
tools/build-appimage-docker.sh
```

The script writes `dist/MorseSkimmer-<version>-x86_64.AppImage`.

It builds two images. The first, `morseskimmer-builder:22.04-v4`, is the reusable
environment: the toolchain, the rebuilt libraries, and the packaging tools. It
holds nothing that depends on the source, so it is built once and kept, and every
later run reuses it. The initial library build takes several minutes. The
second image builds the application, runs `meson test`, and packages the
AppImage.

```sh
./dist/MorseSkimmer-*.AppImage
```

If the host cannot mount AppImages with FUSE, set
`APPIMAGE_EXTRACT_AND_RUN=1` when launching the executable. Recording through
the sound server and desktop playback capture both work with PulseAudio or
PipeWire with `pipewire-pulse`. Under **Settings → Audio**, set **Capture from**
to **Recording device** and select a **PulseAudio** input to record through
either server.

## Build options

- Use `--proxy http://host:port` for downloads inside the build container. The
  script also reads the lowercase `https_proxy` and `http_proxy` environment
  variables. It enables host networking when using a proxy so a proxy
  listening on the host's loopback address is reachable. Docker's own
  registry access uses the daemon's proxy settings.
- Use `--mirror archive.ubuntu.com` to switch from the default Ubuntu mirror.
  The container contacts the apt mirror directly and verifies packages using
  Ubuntu's archive signing keys.
- Use `--out-dir DIR` to choose where the AppImage is copied. The script runs
  the copy step with your user and group IDs so you own the output. It uses
  `sudo -n docker` if your user cannot reach the daemon directly.
- Use `--rebuild-builder` to rebuild the builder image even though it already
  exists, and `--no-cache` to rebuild every layer of both images. Neither is
  needed after an ordinary source change.
- Run `tools/build-appimage-docker.sh --help` for the remaining options.

## What the Dockerfiles do

[packaging/builder.Dockerfile](packaging/builder.Dockerfile) produces the
reusable builder image in three stages.

1. **`runtime`** uses Alpine to build a static AppImage Type 2 launcher with
   XZ support.
2. **`wx`** uses Ubuntu 22.04 to target glibc 2.35. It verifies the wxWidgets
   3.2.9 source archive against its pinned SHA-256 and builds a static GTK3 variant
   with OpenGL enabled and size optimization. Ubuntu 22.04's packaged wxWidgets
   predates the version Morse Skimmer requires.
3. **`builder`** adds Meson 1.3.2 and fetches linuxdeploy and its GTK plugin.
   It builds reduced GTK, GdkPixbuf, PortAudio, PulseAudio, FFTW, and libcurl
   libraries from the Ubuntu source packages.

[packaging/appimage.Dockerfile](packaging/appimage.Dockerfile) starts `FROM`
that image and adds only the steps that need the source: it builds the release
and runs `meson test`, generates a PNG from the same icon artwork as the Windows
build, and packages the binary with the
[desktop entry](packaging/morseskimmer.desktop), linuxdeploy, and its GTK
plugin. It drops unused GTK modules and their dependency chains before packing
with XZ. The completed AppImage is stored in `/artifacts` inside the image.

The build links wxWidgets, PortAudio, single-precision FFTW and libcurl
statically, allowing the linker to discard unused sections. The UI is compiled
for size. The receiver, decoder and FFTW keep release-speed optimization, with
scalar, SSE2 and runtime-dispatched AVX FFT solvers. The packaged PortAudio
build enables ALSA and PulseAudio. The PulseAudio client bundles its private
helpers and drops server-only code.

Packaging keeps the built-in PNG loader and drops GTK print backends, external
input-method modules, GObject introspection data and other image loaders. It
walks the executable's ELF dependency tree, removes unused libraries, and
strips the remaining binaries. The static Type 2 launcher mounts the XZ
SquashFS payload through FUSE and can also extract it.

Meson fetches the libmorsedec revision pinned in
[the wrap file](subprojects/libmorsedec.wrap) when the source is absent from
`subprojects/libmorsedec`; pass `--proxy` if the build host needs one to reach
GitHub for that. A copy present in `subprojects/libmorsedec` is used as-is and
is not refreshed, so remove it after a wrap revision bump to pick up the new
one.

The version and checksum build arguments are at the top of
[packaging/builder.Dockerfile](packaging/builder.Dockerfile). When changing the
wxWidgets version, update its SHA-256 and rebuild with `--rebuild-builder`.
The bundle embeds wxWidgets, single-precision FFTW, PortAudio with ALSA and PulseAudio,
and the HTTP(S) build of libcurl. It includes GTK and the
PulseAudio client, and uses the host's glibc, C++ runtime, graphics stack,
ALSA library, CA certificates, and sound server. FLrig uses libcurl for
HTTP and Super Check Partial uses it for HTTPS. TCI uses Boost.Beast for
WebSockets.

These Docker commands perform the same build and copy steps.

```sh
docker build -f packaging/builder.Dockerfile -t morseskimmer-builder:22.04-v4 .
docker build -f packaging/appimage.Dockerfile \
  --build-arg BUILDER_IMAGE=morseskimmer-builder:22.04-v4 \
  -t morseskimmer-appimage .
mkdir -p dist
docker run --rm --user "$(id -u):$(id -g)" \
  --volume "$PWD/dist:/out" morseskimmer-appimage
```

## Verify the package

From the repository root, extract the image and inspect the executable and
its bundled libraries. The highest required glibc symbol version should be
`GLIBC_2.35` or lower.

```sh
./dist/MorseSkimmer-*.AppImage --appimage-extract
objdump -T squashfs-root/usr/bin/MorseSkimmer squashfs-root/usr/lib/*.so* |
  grep -o 'GLIBC_[0-9.]*' | sort -Vu | tail -1
test -f squashfs-root/usr/lib/libpulse.so.0
test -z "$(find squashfs-root -iname '*jack*.so*')"
ldd -r squashfs-root/usr/bin/MorseSkimmer
```

Check that `ldd -r` reports no missing libraries or undefined symbols. To check
ALSA recording, select a recording device under **View → Settings → Audio**
and feed it a known signal. For desktop capture, select **Desktop playback
(loopback)**, play a CW recording on the selected output, and check the
waterfall.

The x86-64 `0.3.0-dev.2` build measured 11,031,472 bytes (10.52 MiB), down
49.7% from 21,953,016 bytes (20.94 MiB). The package passed all six Meson
tests and smoke tests for kernel ALSA loopback, PulseAudio and PipeWire
playback capture, FLrig HTTP, Super Check Partial HTTPS, and TCI AF and I/Q
streaming and tuning over WebSockets.
