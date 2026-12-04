#!/bin/sh
# Build the client libraries from the same security-patched Jammy sources as
# their headers. Keep the distro libraries installed for the build tools.
set -eu
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
sed -n 's/^deb /deb-src /p' /etc/apt/sources.list > /etc/apt/sources.list.d/client-src.list
apt-get update -qq
apt-get install -y --no-install-recommends m4 libsystemd-dev libsndfile1-dev libasyncns-dev libx11-xcb-dev libssl-dev
apt-get source curl pulseaudio portaudio19 gtk+3.0 fftw3

export CFLAGS="-Os -ffunction-sections -fdata-sections"
export LDFLAGS="-Wl,--gc-sections,--as-needed"
(
    cd portaudio19-*/
    ./configure --enable-static --disable-shared --with-alsa --without-jack
    make -j"$(nproc)" lib/libportaudio.la
    make install
)
(
    cd curl-*/
    # FLrig uses HTTP POST and the callsign database uses HTTPS with redirects.
    ./configure --disable-shared --enable-static --with-openssl \
        --with-ca-path=/etc/ssl/certs --with-ca-bundle=/etc/ssl/certs/ca-certificates.crt \
        --without-libpsl --without-libssh2 --without-librtmp --without-nghttp2 \
        --without-brotli --without-zstd --disable-ldap --disable-ldaps \
        --disable-cookies --disable-alt-svc --disable-hsts \
        --disable-dict --disable-file --disable-ftp --disable-gopher \
        --disable-imap --disable-mqtt --disable-pop3 --disable-rtsp \
        --disable-smb --disable-smtp --disable-telnet --disable-tftp
    make -C lib -j"$(nproc)"
    make -C lib install
    make -C include install
    install -Dm644 libcurl.pc /usr/local/lib/pkgconfig/libcurl.pc
)
(
    cd pulseaudio-*/
    # Fold private client helpers into libpulse. Its upstream export map and
    # section GC discard server-only helpers, including sound-file decoding.
    sed -i "s/libpulsecommon = shared_library(/libpulsecommon = static_library(/" src/meson.build
    # Jammy's Snap/AppArmor patch references daemon-only dependencies in
    # its client build and summary. Supply their disabled values here.
    sed -i "/^subdir('src')/i libapparmor_dep = dependency('', required: false)\nsnap_dep = dependency('', required: false)" meson.build
    # Jammy also gates the client X11 property lookup on daemon support.
    sed -i "/^x11_dep = /a cdata.set('HAVE_X11', 1)" meson.build
    meson setup build --prefix=/usr --sysconfdir=/etc --buildtype=minsize \
        -Db_lto=true -Ddaemon=false \
        -Dtests=false -Dman=false -Ddoxygen=false -Ddatabase=simple \
        -Dx11=enabled -Dasyncns=enabled -Ddbus=enabled
    meson compile -C build pulse
    install -Dm755 "$(realpath build/src/pulse/libpulse.so.0)" /usr/local/lib/libpulse.so.0
    ln -sf libpulse.so.0 /usr/local/lib/libpulse.so
    # Prefer the rebuilt client when Meson resolves pkg-config's linker flags.
    sed 's|^libdir=.*|libdir=/usr/local/lib|' build/libpulse.pc > /usr/local/lib/pkgconfig/libpulse.pc
)
(
    cd fftw3-*/
    # Both FFT users need forward complex and real-to-complex transforms.
    # Keep generic, scalar, SSE2 and runtime-dispatched AVX solvers for all
    # sizes, including non-power-of-two decoder windows at audio sample rates.
    sed -i '/X(reodft_conf_standard)(plnr);/d' api/configure.c
    sed -i '/solvtab_rdft_r2cb), p);/d; /solvtab_rdft_r2r), p);/d' rdft/conf.c
    sed -i '/SOLVTAB(XSIMD(codelet_hc2cbdftv_/d' rdft/simd/common/codlist.c
    CFLAGS="-O3 -ffunction-sections -fdata-sections" ./configure \
        --enable-single --disable-shared --enable-static --disable-fortran \
        --enable-sse2 --enable-avx
    make -j"$(nproc)"
    make install
)
(
    cd gtk+3.0-*/
    # Jammy adds the Ubuntu menu item factory to the Autotools build only.
    sed -i "/'gtkmenushell.c',/a\  'ubuntumenuitemfactory.c'," gtk/meson.build
    meson setup build --prefix=/usr --buildtype=minsize -Db_lto=true \
        -Db_lto_threads=4 -Dintrospection=false -Ddemos=false -Dexamples=false \
        -Dtests=false -Dprint_backends=file -Dcolord=no
    meson compile -C build gtk-3 gdk-3
    for library in gdk gtk; do
        install -m755 "$(realpath "build/$library/lib$library-3.so.0")" "/usr/local/lib/lib$library-3.so.0"
        ln -sf "lib$library-3.so.0" "/usr/local/lib/lib$library-3.so"
    done
)
for source in portaudio19-* curl-* pulseaudio-* gtk+3.0-* fftw3-*; do
    install -Dm644 "$source/debian/copyright" "/usr/local/share/morseskimmer/licenses/$source/copyright"
done
ldconfig
rm -f /etc/apt/sources.list.d/client-src.list
rm -rf /var/lib/apt/lists/*
