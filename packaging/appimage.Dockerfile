# Build a portable Morse Skimmer AppImage on Ubuntu 22.04.
#
# The point of building here rather than on the development host is the libc
# floor: a binary linked against a newer glibc refuses to start on an older one.
# Ubuntu 22.04 pins that floor at glibc 2.35. See APPIMAGE.md.
#
# Morse Skimmer needs wxWidgets 3.2 and Ubuntu 22.04 only packages 3.0.5, so the
# first stage compiles wxWidgets from source. That stage is also the cache
# boundary: a rebuild after a source change reuses it.
#
# Use tools/build-appimage-docker.sh, which supplies the build arguments and
# copies the AppImage out of the image.

ARG UBUNTU_VERSION=22.04
ARG UBUNTU_MIRROR=mirrors.tuna.tsinghua.edu.cn
ARG WX_VERSION=3.2.9
ARG WX_SHA256=fb90f9538bffd6a02edbf80037a0c14c2baf9f509feac8f76ab2a5e4321f112b
ARG MESON_VERSION=1.3.2
ARG LINUXDEPLOY_VERSION=1-alpha-20251107-1
ARG GTK_PLUGIN_COMMIT=7a3fbc31a9e5075073ff8790f26effbac5f84453


FROM ubuntu:${UBUNTU_VERSION} AS wx

ARG DEBIAN_FRONTEND=noninteractive
ARG UBUNTU_MIRROR
ARG WX_VERSION
ARG WX_SHA256
# Declared so the download in this stage uses the proxy when one is given.
ARG http_proxy
ARG https_proxy

# Take packages from the mirror instead of the official archive, and exempt that
# host from the proxy: a nearby mirror answers directly, while the downloads from
# GitHub further down still need the proxy. The build stage inherits both files.
#
# The mirror is addressed over http, as the base image addresses the official
# archive: it ships without ca-certificates, so https cannot be verified yet, and
# apt authenticates the packages themselves with the distribution keyring.
RUN set -eux; \
    sed -i \
      -e "s|http://archive.ubuntu.com/ubuntu|http://${UBUNTU_MIRROR}/ubuntu|g" \
      -e "s|http://security.ubuntu.com/ubuntu|http://${UBUNTU_MIRROR}/ubuntu|g" \
      /etc/apt/sources.list; \
    printf 'Acquire::http::Proxy::%s "DIRECT";\nAcquire::https::Proxy::%s "DIRECT";\n' \
      "${UBUNTU_MIRROR}" "${UBUNTU_MIRROR}" > /etc/apt/apt.conf.d/99-mirror-direct

RUN apt-get update \
 && apt-get install --yes --no-install-recommends \
      build-essential bzip2 ca-certificates curl file \
      libexpat1-dev libgl1-mesa-dev libglu1-mesa-dev libgtk-3-dev \
      libjpeg-dev libpng-dev libtiff-dev libxext-dev libxtst-dev libxxf86vm-dev \
      zlib1g-dev \
 && rm -rf /var/lib/apt/lists/*

# The archive is fetched and verified in its own layer, so that changing the
# build flags below does not download it again. The retries cover a proxy or
# mirror dropping a long transfer; the checksum rejects a damaged result either
# way.
RUN mkdir -p /var/cache/wx \
 && curl --fail --silent --show-error --location \
      --retry 5 --retry-all-errors --retry-delay 3 \
      --output /var/cache/wx/wxWidgets-${WX_VERSION}.tar.bz2 \
      "https://github.com/wxWidgets/wxWidgets/releases/download/v${WX_VERSION}/wxWidgets-${WX_VERSION}.tar.bz2" \
 && echo "${WX_SHA256}  /var/cache/wx/wxWidgets-${WX_VERSION}.tar.bz2" | sha256sum --check --status

# Size measures: -Os in place of wx's default -O2, wxDEBUG_LEVEL=0 and the assert
# machinery dropped by --disable-debug, and a strip pass over the installed
# libraries, which wx installs unstripped. Debug information is off by default in
# wx, so no flag is needed for it.
RUN set -eux; \
    mkdir -p /usr/src/wx; \
    tar -x -C /usr/src/wx --strip-components=1 \
      -f "/var/cache/wx/wxWidgets-${WX_VERSION}.tar.bz2"; \
    cd /usr/src/wx; \
    CFLAGS="-Os" CXXFLAGS="-Os" LDFLAGS="-Wl,--as-needed -Wl,-O1" \
      ./configure \
        --prefix=/usr/local \
        --with-gtk=3 \
        --with-opengl \
        --enable-shared \
        --disable-debug \
        --with-libpng=sys \
        --with-libjpeg=sys \
        --with-libtiff=sys \
        --with-expat=sys \
        --with-zlib=sys; \
    make -j"$(nproc)"; \
    make install; \
    strip --strip-unneeded /usr/local/lib/libwx_*.so.*; \
    ldconfig; \
    rm -rf /usr/src/wx


FROM wx AS build

ARG DEBIAN_FRONTEND=noninteractive
ARG MESON_VERSION
ARG LINUXDEPLOY_VERSION
ARG GTK_PLUGIN_COMMIT
ARG http_proxy
ARG https_proxy

# libcairo2-dev libcurl4-openssl-dev libfftw3-dev libpulse-dev portaudio19-dev are the
# project's own dependencies; libgtk-3-dev arrives with the wx stage.
#
# The rest is what linuxdeploy and its GTK plugin shell out to:
# patchelf and file for linuxdeploy itself, squashfs-tools to build the image,
# dpkg-dev for dpkg-architecture, libgdk-pixbuf2.0-bin for
# gdk-pixbuf-query-loaders, libgtk-3-bin for gtk-query-immodules-3.0,
# libglib2.0-bin for glib-compile-schemas and gsettings, librsvg2-common so the
# SVG loader is present to be bundled.
RUN apt-get update \
 && apt-get install --yes --no-install-recommends \
      dpkg-dev file git ninja-build patchelf pkg-config python3-pip squashfs-tools \
      libcairo2-dev libcurl4-openssl-dev libfftw3-dev libpulse-dev portaudio19-dev \
      libgdk-pixbuf2.0-bin libglib2.0-bin libgtk-3-bin gtk-update-icon-cache \
      librsvg2-common \
 && rm -rf /var/lib/apt/lists/*

# Ubuntu 22.04 packages meson 0.61 and meson.build requires 0.63.
RUN pip3 install --no-cache-dir "meson==${MESON_VERSION}"

WORKDIR /src
COPY . /src/

# The application and libmorsedec keep meson's release -O3: they carry the
# decoding DSP, so the size optimization stays confined to wx.
RUN meson setup build --buildtype=release \
 && meson compile -C build MorseSkimmer \
 && meson test -C build --print-errorlogs

# The AppImage icon, drawn by the same code that renders the Windows .ico.
RUN python3 tools/render_icons.py --png /tmp/morseskimmer.png --size 256

RUN set -eux; \
    curl --fail --silent --show-error --location \
      --retry 5 --retry-all-errors --retry-delay 3 \
      --output /usr/local/bin/linuxdeploy \
      "https://github.com/linuxdeploy/linuxdeploy/releases/download/${LINUXDEPLOY_VERSION}/linuxdeploy-x86_64.AppImage"; \
    curl --fail --silent --show-error --location \
      --retry 5 --retry-all-errors --retry-delay 3 \
      --output /usr/local/bin/linuxdeploy-plugin-gtk \
      "https://raw.githubusercontent.com/linuxdeploy/linuxdeploy-plugin-gtk/${GTK_PLUGIN_COMMIT}/linuxdeploy-plugin-gtk.sh"; \
    chmod +x /usr/local/bin/linuxdeploy /usr/local/bin/linuxdeploy-plugin-gtk

# linuxdeploy is itself an AppImage and a build container has no FUSE, so let the
# runtime unpack itself first. The GTK plugin then fills the AppDir with the GTK
# stack, its gdk-pixbuf loaders, and compiled GSettings schemas, and linuxdeploy
# adds the project's own libraries, leaving the excludelist to the host.
#
# libjack is the one exception. The bundled PortAudio links it directly, so its
# absence stops the application from loading at all, and a desktop without JACK
# has no reason to provide it. The excludelist assumes the host's own PortAudio,
# which host packaging would have given the dependency.
RUN set -eux; \
    version="$(meson introspect build --projectinfo | python3 -c 'import json,sys; print(json.load(sys.stdin)["version"])')"; \
    jack="$(ldconfig -p | awk '/libjack\.so\.0 .*=>/ { print $NF; exit }')"; \
    test -n "$jack"; \
    export APPIMAGE_EXTRACT_AND_RUN=1; \
    export LINUXDEPLOY_OUTPUT_VERSION="$version"; \
    export OUTPUT="MorseSkimmer-${version}-x86_64.AppImage"; \
    mkdir -p /artifacts; \
    linuxdeploy --appdir AppDir --plugin gtk \
      --executable build/MorseSkimmer \
      --desktop-file packaging/morseskimmer.desktop \
      --icon-file /tmp/morseskimmer.png \
      --library "$jack" \
      --output appimage; \
    mv "$OUTPUT" /artifacts/; \
    rm -rf AppDir

# docker run --user <uid>:<gid> --volume <dist>:/out writes the AppImage out
# owned by the caller.
CMD ["sh", "-c", "mkdir -p /out && cp /artifacts/*.AppImage /out/ && ls -l /out"]
