# The reusable Morse Skimmer build environment: Ubuntu 22.04 with the toolchain,
# the compiled wxWidgets 3.2, and the packaging tools already in place.
#
# Nothing here depends on the project's source, so this image changes only when a
# dependency version does. packaging/appimage.Dockerfile builds FROM the result,
# which leaves a per-edit AppImage rebuild doing just the compile, the tests, and
# the linuxdeploy pass. Build it with tools/build-appimage-docker.sh, which does
# this step first and tags the result.
#
# Ubuntu 22.04 is the point of the image, not an incidental choice: it pins the
# libc floor at glibc 2.35, and a binary linked against a newer glibc refuses to
# start on an older one. See APPIMAGE.md.

ARG UBUNTU_VERSION=22.04
ARG UBUNTU_MIRROR=mirrors.tuna.tsinghua.edu.cn
ARG WX_VERSION=3.2.9
ARG WX_SHA256=fb90f9538bffd6a02edbf80037a0c14c2baf9f509feac8f76ab2a5e4321f112b
ARG MESON_VERSION=1.3.2
ARG LINUXDEPLOY_VERSION=1-alpha-20251107-1
ARG GTK_PLUGIN_COMMIT=7a3fbc31a9e5075073ff8790f26effbac5f84453
ARG PORTAUDIO_REVISION=4587471ea9f6b45e69f96c213f9d9512c2fff3b7
ARG PORTAUDIO_SHA256=fa84ca4465ac5b7b13845818437c36e601a8c8ee8f2a35b464df9528ced3b0e6


FROM alpine:3.21 AS runtime

ARG http_proxy
ARG https_proxy
RUN apk add --no-cache bash alpine-sdk util-linux file autoconf automake libtool \
    xz xz-dev xz-static eudev-dev gettext-dev linux-headers meson clang curl
COPY packaging/build-appimage-runtime.sh /tmp/build-appimage-runtime.sh
RUN bash /tmp/build-appimage-runtime.sh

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
# GitHub further down still need the proxy. The builder stage inherits both files.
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

# Size measures: -Os in place of wx's default -O2, wxDEBUG_LEVEL=0 and asserts
# disabled, with section boundaries so the final link can discard unused code.
RUN set -eux; \
    mkdir -p /usr/src/wx; \
    tar -x -C /usr/src/wx --strip-components=1 \
      -f "/var/cache/wx/wxWidgets-${WX_VERSION}.tar.bz2"; \
    cd /usr/src/wx; \
    CFLAGS="-Os -ffunction-sections -fdata-sections" CXXFLAGS="-Os -ffunction-sections -fdata-sections" LDFLAGS="-Wl,--as-needed -Wl,-O1" \
      ./configure \
        --prefix=/usr/local \
        --with-gtk=3 \
        --with-opengl \
        --disable-shared \
        --disable-debug --disable-stc --disable-richtext --disable-ribbon \
        --disable-propgrid --disable-aui --disable-xrc --disable-webview \
        --disable-mediactrl --disable-printarch --disable-postscript \
        --disable-html --disable-htmlhelp --disable-webrequest \
        --with-libpng=sys \
        --without-libjpeg \
        --without-libtiff \
        --with-expat=sys \
        --with-zlib=sys; \
    make -j"$(nproc)"; \
    make install; \
    ldconfig; \
    rm -rf /usr/src/wx


FROM wx AS builder

ARG DEBIAN_FRONTEND=noninteractive
ARG MESON_VERSION
ARG LINUXDEPLOY_VERSION
ARG GTK_PLUGIN_COMMIT
ARG http_proxy
ARG https_proxy

# libboost-dev libcairo2-dev libssl-dev libfftw3-dev libpulse-dev portaudio19-dev are the
# project's own dependencies; libgtk-3-dev arrives with the wx stage.
#
# The rest is what linuxdeploy and its GTK plugin shell out to:
# patchelf and file for linuxdeploy itself, squashfs-tools to build the image,
# dpkg-dev for dpkg-architecture, libgdk-pixbuf2.0-bin for
# gdk-pixbuf-query-loaders, libgtk-3-bin for gtk-query-immodules-3.0,
# libglib2.0-bin for glib-compile-schemas and gsettings.
#
# librsvg2-common is deliberately not installed, and neither is librsvg2-2 with
# it. The GTK plugin bundles librsvg and the whole gdk-pixbuf loader directory
# unconditionally, and the SVG loader pulls a chain that dwarfs the application:
# librsvg needs libxml2, libxml2 needs libicuuc, and libicuuc needs libicudata,
# which alone is 9 MB of locale tables -- around 38% of the packaged image, for
# an SVG decoder nothing here loads. Only adwaita-icon-theme Recommends it, and
# --no-install-recommends ignores that; the theme ships PNG icons too, which is
# what GTK falls back to.
RUN apt-get update \
 && apt-get install --yes --no-install-recommends \
      dpkg-dev file git ninja-build patchelf pkg-config python3-pip squashfs-tools \
      libboost-dev libcairo2-dev libssl-dev libfftw3-dev libpulse-dev portaudio19-dev \
      libgdk-pixbuf2.0-bin libglib2.0-bin libgtk-3-bin gtk-update-icon-cache \
 && rm -rf /var/lib/apt/lists/*

# Ubuntu 22.04 packages meson 0.61 and meson.build requires 0.63.
RUN pip3 install --no-cache-dir "meson==${MESON_VERSION}"

# Fetched here rather than in the application image so that a source edit does
# not send the build back to GitHub for them. Neither depends on the project.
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

COPY packaging/build-client-libs.sh /tmp/build-client-libs.sh
RUN sh /tmp/build-client-libs.sh && rm /tmp/build-client-libs.sh

COPY --from=runtime /usr/local/bin/appimage-runtime /usr/local/bin/appimage-runtime

# The application uses PNG artwork. Keep the built-in PNG loader and leave
# the distro pixbuf binaries available to linuxdeploy's GTK plugin.
RUN set -eux; \
    sed -n 's/^deb /deb-src /p' /etc/apt/sources.list > /etc/apt/sources.list.d/pixbuf-src.list; \
    apt-get update -qq; \
    cd /tmp; apt-get source gdk-pixbuf; cd gdk-pixbuf-*/; \
    meson setup build --prefix=/usr --buildtype=minsize -Db_lto=true \
      -Dintrospection=disabled -Dman=false -Dinstalled_tests=false \
      -Djpeg=disabled -Dtiff=disabled -Dbuiltin_loaders=png; \
    meson compile -C build gdk_pixbuf-2.0; \
    install -Dm755 "$(realpath build/gdk-pixbuf/libgdk_pixbuf-2.0.so.0)" \
      /usr/local/share/morseskimmer/libgdk_pixbuf-2.0.so.0; \
    install -Dm644 debian/copyright /usr/local/share/morseskimmer/licenses/gdk-pixbuf/copyright; \
    cd /; rm -rf /tmp/gdk-pixbuf* /var/lib/apt/lists/*; \
    rm /etc/apt/sources.list.d/pixbuf-src.list

# Jammy's PortAudio predates the PulseAudio host API. This revision also keeps
# ALSA available when no PulseAudio server is running.
ARG PORTAUDIO_REVISION
ARG PORTAUDIO_SHA256
COPY packaging/build-portaudio.sh /tmp/build-portaudio.sh
RUN sh /tmp/build-portaudio.sh && rm /tmp/build-portaudio.sh
