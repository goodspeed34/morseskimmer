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

ARG BUILDER_IMAGE=morseskimmer-builder:22.04-v4

FROM ${BUILDER_IMAGE} AS build

# Only needed if libmorsedec is absent from subprojects/, where Meson would
# fetch the revision pinned in the wrap file.
ARG http_proxy
ARG https_proxy

WORKDIR /src
COPY . /src/

# The receiver and decoder keep release -O3 for DSP. The UI uses -Os. The
# gettext catalog is built by default but is not a dependency of the
# application, so the narrower compile below has to name it for the install
# step further down.
RUN LDFLAGS="-Wl,--gc-sections,--as-needed" meson setup build --buildtype=release \
      -Db_lto=true -Dappimage=true -Dsoapysdr=disabled \
 && meson compile -C build MorseSkimmer morseskimmer-zh_CN-catalog \
 && meson test -C build --print-errorlogs

# The AppImage icon, drawn by the same code that renders the Windows .ico.
RUN python3 tools/render_icons.py --png /tmp/morseskimmer.png --size 256

# linuxdeploy is itself an AppImage and a build container has no FUSE, so let the
# runtime unpack itself first. The GTK plugin then fills the AppDir with the GTK
# stack, its gdk-pixbuf loaders, and compiled GSettings schemas, and linuxdeploy
# adds the project's own libraries, leaving the excludelist to the host.
# The distro's Broadway input module expects a backend absent from our GTK.
RUN rm -f /usr/lib/x86_64-linux-gnu/gtk-3.0/3.0.0/immodules/im-broadway.so \
 && APPIMAGE_EXTRACT_AND_RUN=1 linuxdeploy --appdir AppDir --plugin gtk \
      --executable build/MorseSkimmer \
      --desktop-file packaging/morseskimmer.desktop \
      --icon-file /tmp/morseskimmer.png

# Bundle the Simplified Chinese gettext catalog beside the application data.
RUN install -D build/locale/zh_CN/LC_MESSAGES/morseskimmer.mo \
    AppDir/usr/share/locale/zh_CN/LC_MESSAGES/morseskimmer.mo

# Four things the GTK plugin copies wholesale serve nothing here, and
# linuxdeploy then pulls in their dependencies:
#
#   * the GObject-introspection typelibs, which exist for the language bindings
#     and which a C++ program loads none of;
#   * the GTK print backends, loaded only once a print dialog opens;
#   * the input-method modules, for input methods this application has no use
#     for;
#   * the gdk-pixbuf loaders, which decode formats nothing here reads. PNG
#     needs no loader at all -- gdk-pixbuf has it built in, which is why the
#     source image ships no png loader to begin with -- and the window and
#     toolbar artwork is PNG.
#
# Between them they carry CUPS, colord, lcms2, avahi and udev.
#
# AppRun points GTK_PATH, GTK_IM_MODULE_FILE and GDK_PIXBUF_MODULE_FILE into
# these directories, so the caches are emptied rather than deleted: a missing
# cache is a warning at every start, an empty one is silence.
#
RUN set -eux; \
    rm -rf AppDir/usr/lib/girepository-1.0; \
    rm -f AppDir/usr/lib/gtk-3.0/3.0.0/printbackends/*.so \
          AppDir/usr/lib/gtk-3.0/3.0.0/immodules/*.so \
          AppDir/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders/*.so \
          AppDir/usr/lib/im-*.so \
          AppDir/usr/lib/libprintbackend-*.so \
          AppDir/usr/lib/libpixbufloader-*.so; \
    : > AppDir/usr/lib/gtk-3.0/3.0.0/immodules.cache; \
    : > AppDir/usr/lib/gdk-pixbuf-2.0/2.10.0/loaders.cache; \
    rm -f AppDir/usr/share/glib-2.0/schemas/*.xml AppDir/usr/share/glib-2.0/schemas/*.override; \
    mkdir -p AppDir/usr/share/doc; \
    cp -r /usr/local/share/morseskimmer/licenses AppDir/usr/share/doc/morseskimmer; \
    cp LICENSE AppDir/usr/share/doc/morseskimmer/COPYING; \
    tar -xOf /var/cache/wx/wxWidgets-*.tar.bz2 --wildcards '*/docs/licence.txt' > AppDir/usr/share/doc/morseskimmer/wxWidgets.txt; \
    install -m755 /usr/local/share/morseskimmer/libgdk_pixbuf-2.0.so.0 AppDir/usr/lib/libgdk_pixbuf-2.0.so.0; \
    patchelf --set-rpath '$ORIGIN' AppDir/usr/lib/libgdk_pixbuf-2.0.so.0; \
    python3 packaging/prune-appdir.py; \
    test -z "$(find AppDir -iname '*jack*.so*')"; \
    ldd -r AppDir/usr/bin/MorseSkimmer > /tmp/link-check; \
    ! grep -E 'not found|undefined symbol' /tmp/link-check
# Pack the payload for the XZ-enabled Type 2 runtime.
RUN set -eux; \
    version="$(meson introspect build --projectinfo | python3 -c 'import json,sys; print(json.load(sys.stdin)["version"])')"; \
    mkdir -p /artifacts; \
    output="/artifacts/MorseSkimmer-${version}-x86_64.AppImage"; \
    ln -sf morseskimmer.png AppDir/.DirIcon; \
    mksquashfs AppDir /tmp/payload.squashfs -noappend -all-root -no-exports \
      -no-xattrs -mkfs-time 0 -comp xz -b 1M -Xbcj x86 -no-progress; \
    cp /usr/local/bin/appimage-runtime "$output"; \
    cat /tmp/payload.squashfs >> "$output"; \
    chmod 755 "$output"; \
    cd /tmp; "$output" --appimage-extract usr/bin/MorseSkimmer; \
    cmp /src/AppDir/usr/bin/MorseSkimmer squashfs-root/usr/bin/MorseSkimmer; \
    rm -rf squashfs-root payload.squashfs /src/AppDir

# docker run --user <uid>:<gid> --volume <dist>:/out writes the AppImage out
# owned by the caller.
CMD ["sh", "-c", "mkdir -p /out && cp /artifacts/*.AppImage /out/ && ls -l /out"]
