# Build the Linux AppImage

Use an x86-64 Linux host with Docker and access to the Docker daemon. Run the
build script from the repository root.

```sh
tools/build-appimage-docker.sh
```

The script writes `dist/MorseSkimmer-<version>-x86_64.AppImage`. The first run
compiles wxWidgets and takes several minutes. Later runs reuse Docker's cached
wxWidgets stage.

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
- Run `tools/build-appimage-docker.sh --help` for the remaining options.

## What the Dockerfile does

[packaging/appimage.Dockerfile](packaging/appimage.Dockerfile) has two stages.

1. **`wx`** uses Ubuntu 22.04 to target glibc 2.35. It verifies the wxWidgets
   3.2.9 source archive against its pinned SHA-256 and builds the GTK3 variant
   with OpenGL enabled. Ubuntu 22.04's packaged wxWidgets predates the version
   Morse Skimmer requires.
2. **`build`** adds Meson 1.3.2, the audio and DSP development libraries, and
   the packaging tools. It builds the release and runs `meson test`.
   Meson fetches the libmorsedec revision pinned in
   [the wrap file](subprojects/libmorsedec.wrap) when the source is absent
   from `subprojects/libmorsedec`. The stage generates a PNG from the same
   icon artwork as the Windows build and packages the binary with the
   [desktop entry](packaging/morseskimmer.desktop), linuxdeploy, and its GTK
   plugin. The completed AppImage is stored in `/artifacts` inside the image.

The version and checksum build arguments are at the top of the Dockerfile.
When changing the wxWidgets version, update its SHA-256 as well. The bundle
includes GTK, wxWidgets, FFTW, PortAudio, libcurl, the PulseAudio client
library, and `libjack.so.0` for PortAudio. It uses the host's glibc, C++
runtime, graphics stack, ALSA library, and audio server.

These Docker commands perform the same build and copy steps.

```sh
docker build -f packaging/appimage.Dockerfile -t morseskimmer-appimage .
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
