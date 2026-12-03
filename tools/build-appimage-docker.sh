#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Build the Morse Skimmer AppImage inside an Ubuntu 22.04 container and copy it
# into dist/. APPIMAGE.md explains what the image does and why it builds there.
#
# Usage: tools/build-appimage-docker.sh [options]
#
#   --out-dir DIR   Directory that receives the AppImage (default: dist)
#   --tag NAME      Tag for the builder image (default: morseskimmer-appimage)
#   --proxy URL     Proxy for the container's downloads, such as
#                   http://127.0.0.1:7890. Defaults to http_proxy/https_proxy.
#   --mirror HOST   Ubuntu package mirror (default: mirrors.tuna.tsinghua.edu.cn)
#   --no-cache      Rebuild every image layer
#   --keep-image    Leave the builder image in place afterwards
#   -h, --help      Show this help
#
# Docker is used directly when the daemon is reachable and through "sudo -n"
# otherwise. Layers are cached, so a rebuild after a source change reuses the
# wxWidgets stage.

set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
out_dir=dist
tag=morseskimmer-appimage
no_cache=0
keep_image=0
proxy=${https_proxy:-${http_proxy:-}}
mirror=

usage() { sed -n '4,21p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

while (($#)); do
  case "$1" in
    --out-dir)    out_dir=${2:?--out-dir needs a value}; shift 2 ;;
    --tag)        tag=${2:?--tag needs a value}; shift 2 ;;
    --proxy)      proxy=${2:?--proxy needs a value}; shift 2 ;;
    --mirror)     mirror=${2:?--mirror needs a value}; shift 2 ;;
    --no-cache)   no_cache=1; shift ;;
    --keep-image) keep_image=1; shift ;;
    -h|--help)    usage; exit 0 ;;
    *) printf 'Unknown option: %s\n\n' "$1" >&2; usage >&2; exit 2 ;;
  esac
done

case "$out_dir" in /*) ;; *) out_dir="$root/$out_dir" ;; esac

step() { printf '\n==> %s\n' "$*"; }
note() { printf '    %s\n' "$*"; }
die()  { printf 'error: %s\n' "$*" >&2; exit 1; }

[ -f "$root/packaging/appimage.Dockerfile" ] || die "packaging/appimage.Dockerfile is missing"

# ---------------------------------------------------------------- docker -----

docker_cmd=()
if docker info >/dev/null 2>&1; then
  docker_cmd=(docker)
elif sudo -n docker info >/dev/null 2>&1; then
  docker_cmd=(sudo -n docker)
  note "Using 'sudo -n docker'; joining the docker group avoids the indirection."
else
  die "cannot reach the Docker daemon. Start it, or run this as a user that can."
fi

# ---------------------------------------------------------------- build ------

build=("${docker_cmd[@]}" build --file "$root/packaging/appimage.Dockerfile" --tag "$tag")
((no_cache)) && build+=(--no-cache)
[ -n "$mirror" ] && build+=(--build-arg "UBUNTU_MIRROR=$mirror")
# Pass the proxy explicitly either way. The daemon may export its own proxy
# settings to build containers, and setting these empty keeps a build without a
# proxy from inheriting one that only resolves under host networking.
build+=(--build-arg "http_proxy=$proxy" --build-arg "https_proxy=$proxy")
if [ -n "$proxy" ]; then
  # A proxy on the host's loopback is only reachable from the build container
  # with host networking.
  build+=(--network=host)
  note "Downloads will use $proxy"
fi
build+=("$root")

step "Building the AppImage (this compiles wxWidgets on the first run)"
"${build[@]}"

# --------------------------------------------------------------- extract -----

step "Copying the AppImage into $out_dir"
mkdir -p "$out_dir"
# Run as the invoking user so the file is not left owned by root.
"${docker_cmd[@]}" run --rm \
  --user "$(id -u):$(id -g)" \
  --volume "$out_dir:/out" \
  "$tag"

if ((!keep_image)); then
  "${docker_cmd[@]}" image rm "$tag" >/dev/null 2>&1 || true
fi

# ---------------------------------------------------------------- report -----

shopt -s nullglob
artifacts=("$out_dir"/*.AppImage)
if ((${#artifacts[@]} == 0)); then
  die "the build reported success but produced no AppImage in $out_dir"
fi
chmod 755 "${artifacts[@]}"

step "Done"
for artifact in "${artifacts[@]}"; do
  note "$artifact ($(du -h "$artifact" | cut -f1))"
done
