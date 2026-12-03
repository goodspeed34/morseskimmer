# Build a portable Morse Skimmer AppImage on top of the reusable builder image.
#
# The heavy environment -- the toolchain, wxWidgets 3.2, the packaging tools --
# lives in morseskimmer-builder, which packaging/builder.Dockerfile produces and
# which nothing here changes. That leaves this file with only the steps that
# depend on the source, so a per-edit rebuild is the compile, the tests, and the
# linuxdeploy pass.
#
# tools/build-appimage-docker.sh builds the builder image when it is missing and
# then builds this one, and copies the AppImage out. See APPIMAGE.md.

ARG BUILDER_IMAGE=morseskimmer-builder:22.04-v2

FROM ${BUILDER_IMAGE} AS build

# Only needed if libmorsedec is absent from subprojects/, where Meson would
# fetch the revision pinned in the wrap file.
ARG http_proxy
ARG https_proxy

WORKDIR /src
COPY . /src/

# The application and libmorsedec keep meson's release -O3: they carry the
# decoding DSP, so the size optimization stays confined to wx.
RUN meson setup build --buildtype=release -Dappimage=true \
 && meson compile -C build MorseSkimmer \
 && meson test -C build --print-errorlogs

# The AppImage icon, drawn by the same code that renders the Windows .ico.
RUN python3 tools/render_icons.py --png /tmp/morseskimmer.png --size 256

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
    jack="$(ldconfig -p | awk '/libjack\.so\.0 .*=>/ { print $NF; exit }')"; \
    test -n "$jack"; \
    export APPIMAGE_EXTRACT_AND_RUN=1; \
    linuxdeploy --appdir AppDir --plugin gtk \
      --executable build/MorseSkimmer \
      --desktop-file packaging/morseskimmer.desktop \
      --icon-file /tmp/morseskimmer.png \
      --library "$jack"

# The GTK plugin copies the GObject-introspection typelibs wholesale, and they
# are of no use here: they exist for the language bindings, and a C++ program
# loads none of them. Drop them before the AppDir is packaged.
RUN rm -rf AppDir/usr/lib/girepository-1.0

# Packaging runs as its own linuxdeploy pass, without --plugin, so the typelibs
# are not deployed again.
RUN set -eux; \
    version="$(meson introspect build --projectinfo | python3 -c 'import json,sys; print(json.load(sys.stdin)["version"])')"; \
    export APPIMAGE_EXTRACT_AND_RUN=1; \
    export LINUXDEPLOY_OUTPUT_VERSION="$version"; \
    export OUTPUT="MorseSkimmer-${version}-x86_64.AppImage"; \
    mkdir -p /artifacts; \
    linuxdeploy --appdir AppDir --output appimage; \
    mv "$OUTPUT" /artifacts/; \
    rm -rf AppDir

# docker run --user <uid>:<gid> --volume <dist>:/out writes the AppImage out
# owned by the caller.
CMD ["sh", "-c", "mkdir -p /out && cp /artifacts/*.AppImage /out/ && ls -l /out"]
