#!/bin/sh
# Build PortAudio for the AppImage with ALSA and PulseAudio support.
set -eu
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

curl --fail --silent --show-error --location --retry 5 --retry-all-errors --retry-delay 3 \
    --output portaudio.tar.gz "https://codeload.github.com/PortAudio/portaudio/tar.gz/${PORTAUDIO_REVISION}"
printf '%s  portaudio.tar.gz\n' "$PORTAUDIO_SHA256" | sha256sum --check --status
tar -xf portaudio.tar.gz
cd "portaudio-$PORTAUDIO_REVISION"

export CFLAGS="-Os -ffunction-sections -fdata-sections"
export LDFLAGS="-Wl,--gc-sections,--as-needed"
./configure --enable-static --disable-shared --with-alsa --with-pulseaudio --without-jack --without-oss --without-sndio
make -j"$(nproc)" lib/libportaudio.la
nm lib/.libs/libportaudio.a | grep -q ' T PaPulseAudio_Initialize$'
nm lib/.libs/libportaudio.a | grep -q ' T PaAlsa_Initialize$'
make install
install -Dm644 LICENSE.txt /usr/local/share/morseskimmer/licenses/portaudio/LICENSE.txt
