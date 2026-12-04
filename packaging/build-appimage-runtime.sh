#!/bin/bash
# Build the Type 2 launcher with the one decompressor used by the payload.
set -euo pipefail
commit=fedfad51acc2860b2916a1eef32ba4a500ff31ef
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
curl -fsSL --retry 5 "https://codeload.github.com/AppImage/type2-runtime/tar.gz/$commit" -o runtime.tar.gz
echo 'e27ea3c837e9c660e1a9a2993b673ae93bbb53077330efba8654031e302d4e8e  runtime.tar.gz' | sha256sum -c -
tar xf runtime.tar.gz
cd "type2-runtime-$commit"
sed -i 's/^wget /curl -fsSL --retry 5 --retry-all-errors -O /' scripts/common/install-dependencies.sh
sed -i 's|https://github.com/vasi/squashfuse/archive/|https://codeload.github.com/vasi/squashfuse/tar.gz/refs/tags/|; s|tags/0.5.2.tar.gz|tags/0.5.2|' scripts/common/install-dependencies.sh
sed -i '/^curl .*squashfuse/s/ -O / -o 0.5.2.tar.gz /' scripts/common/install-dependencies.sh
sed -i '/^\.\/autogen.sh/i sed -i "/^SQ_CHECK_DECOMPRESS/ { /\\[XZ\\]/!d; }" configure.ac' scripts/common/install-dependencies.sh
bash scripts/common/install-dependencies.sh
printf '%s\n' "$commit" > src/runtime/version
sed -i 's/-lzstd -lz -lfuse3 -lmimalloc/-llzma -lfuse3/' src/runtime/Makefile
bash scripts/build-runtime.sh
install -Dm755 out/runtime-x86_64 /usr/local/bin/appimage-runtime
