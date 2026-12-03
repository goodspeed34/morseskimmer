# Build the Linux AppImage

Use an x86-64 Linux host with Docker and access to the Docker daemon. Run the
build script from the repository root.

```sh
tools/build-appimage-docker.sh
```

The script writes `dist/MorseSkimmer-<version>-x86_64.AppImage`.

It builds two images. The first, `morseskimmer-builder:22.04-v2`, is the reusable
environment: the toolchain, the compiled wxWidgets, and the packaging tools. It
holds nothing that depends on the source, so it is built once and kept, and every
later run reuses it. Only the first run compiles wxWidgets, and that run takes
several minutes. The second image is the application, built on top of the first,
and it is the disposable one. A rebuild after a source edit is therefore just the
compile, `meson test`, and the linuxdeploy pass.

```sh
./dist/MorseSkimmer-*.AppImage
```

If the host cannot mount AppImages with FUSE, set
`APPIMAGE_EXTRACT_AND_RUN=1` when launching the executable. For desktop
playback capture, the host needs PulseAudio or PipeWire with `pipewire-pulse`.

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
reusable builder image and has two stages.

1. **`wx`** uses Ubuntu 22.04 to target glibc 2.35. It verifies the wxWidgets
   3.2.9 source archive against its pinned SHA-256 and builds the GTK3 variant
   with OpenGL enabled. Ubuntu 22.04's packaged wxWidgets predates the version
   Morse Skimmer requires.
2. **`builder`** adds Meson 1.3.2, the audio and DSP development libraries, and
   the packaging tools, then fetches linuxdeploy and its GTK plugin. Fetching
   those here rather than in the application image keeps a source edit from
   sending the build back to GitHub for them.

[packaging/appimage.Dockerfile](packaging/appimage.Dockerfile) starts `FROM`
that image and adds only the steps that need the source: it builds the release
and runs `meson test`, generates a PNG from the same icon artwork as the Windows
build, and packages the binary with the
[desktop entry](packaging/morseskimmer.desktop), linuxdeploy, and its GTK
plugin. The completed AppImage is stored in `/artifacts` inside the image.

Meson fetches the libmorsedec revision pinned in
[the wrap file](subprojects/libmorsedec.wrap) when the source is absent from
`subprojects/libmorsedec`; pass `--proxy` if the build host needs one to reach
GitHub for that.

The version and checksum build arguments are at the top of
[packaging/builder.Dockerfile](packaging/builder.Dockerfile). When changing the
wxWidgets version, update its SHA-256 as well, and rebuild the builder with
`--rebuild-builder`. The bundle includes GTK, wxWidgets, FFTW, PortAudio,
libcurl, the PulseAudio client library, and `libjack.so.0` for PortAudio. It
uses the host's glibc, C++ runtime, graphics stack, ALSA library, and audio
server.

These Docker commands perform the same build and copy steps.

```sh
docker build -f packaging/builder.Dockerfile -t morseskimmer-builder:22.04-v2 .
docker build -f packaging/appimage.Dockerfile \
  --build-arg BUILDER_IMAGE=morseskimmer-builder:22.04-v2 \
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
ls squashfs-root/usr/lib/libpulse.so.0 squashfs-root/usr/lib/libjack.so.0
```

On a Linux desktop, launch the AppImage, select **Desktop playback
(loopback)** under **View → Settings → Audio**, and start the receiver.
Play a CW recording on the selected output and check for a signal in the
waterfall.
