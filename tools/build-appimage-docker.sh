#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Build the Morse Skimmer AppImage inside an Ubuntu 22.04 container and copy it
# into dist/. APPIMAGE.md explains what the images do and why they build there.
#
# Two images are involved. packaging/builder.Dockerfile produces the reusable
# environment -- toolchain, wxWidgets 3.2, packaging tools -- and is built once
# and kept. packaging/appimage.Dockerfile builds the application on top of it and
# is the throwaway one. The builder image is reused on every later run, so a
# rebuild after a source change skips the wxWidgets compile entirely.
#
# Usage: tools/build-appimage-docker.sh [options]
#
#   --out-dir DIR     Directory that receives the AppImage (default: dist)
#   --tag NAME        Tag for the application image (default: morseskimmer-appimage)
#   --builder-tag NAME
#                     Tag for the builder image (default: morseskimmer-builder:22.04-v3)
#   --rebuild-builder Rebuild the builder image even when it already exists
#   --proxy URL       Proxy for the container's downloads, such as
#                     http://127.0.0.1:7890. Defaults to http_proxy/https_proxy.
#   --mirror HOST     Ubuntu package mirror (default: mirrors.tuna.tsinghua.edu.cn)
#   --no-cache        Rebuild every image layer, builder image included
#   --keep-image      Leave the application image in place afterwards
#   -h, --help        Show this help
#
# Docker is used directly when the daemon is reachable and through "sudo -n"
# otherwise.

set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
out_dir=dist
tag=morseskimmer-appimage
builder_tag=morseskimmer-builder:22.04-v3
no_cache=0
keep_image=0
rebuild_builder=0
proxy=${https_proxy:-${http_proxy:-}}
mirror=

usage() { sed -n '4,26p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

while (($#)); do
  case "$1" in
    --out-dir)         out_dir=${2:?--out-dir needs a value}; shift 2 ;;
    --tag)             tag=${2:?--tag needs a value}; shift 2 ;;
    --builder-tag)     builder_tag=${2:?--builder-tag needs a value}; shift 2 ;;
    --rebuild-builder) rebuild_builder=1; shift ;;
    --proxy)           proxy=${2:?--proxy needs a value}; shift 2 ;;
    --mirror)          mirror=${2:?--mirror needs a value}; shift 2 ;;
    --no-cache)        no_cache=1; shift ;;
    --keep-image)      keep_image=1; shift ;;
    -h|--help)         usage; exit 0 ;;
    *) printf 'Unknown option: %s\n\n' "$1" >&2; usage >&2; exit 2 ;;
  esac
done

case "$out_dir" in /*) ;; *) out_dir="$root/$out_dir" ;; esac

step() { printf '\n==> %s\n' "$*"; }
note() { printf '    %s\n' "$*"; }
die()  { printf 'error: %s\n' "$*" >&2; exit 1; }

[ -f "$root/packaging/builder.Dockerfile" ] || die "packaging/builder.Dockerfile is missing"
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

# A running AppImage holds its own file open for execution, and copying over it
# fails with ETXTBSY. The copy happens inside the container, so the failure would
# otherwise surface as an opaque error from there, after the whole build. Probe
# first: opening for append succeeds unless the file is being executed.
shopt -s nullglob
for existing in "$out_dir"/*.AppImage; do
  if ! { : >> "$existing"; } 2>/dev/null; then
    die "$(basename "$existing") is running or not writable. Close it and run this again."
  fi
done

# Common build arguments: the mirror the base image's apt talks to, and the proxy
# the GitHub downloads go through.
build_args=()
[ -n "$mirror" ] && build_args+=(--build-arg "UBUNTU_MIRROR=$mirror")
# Pass the proxy explicitly either way. The daemon may export its own proxy
# settings to build containers, and setting these empty keeps a build without a
# proxy from inheriting one that only resolves under host networking.
build_args+=(--build-arg "http_proxy=$proxy" --build-arg "https_proxy=$proxy")
if [ -n "$proxy" ]; then
  # A proxy on the host's loopback is only reachable from the build container
  # with host networking.
  build_args+=(--network=host)
  note "Downloads will use $proxy"
fi

# --------------------------------------------------------------- builder -----

have_builder=0
if "${docker_cmd[@]}" image inspect "$builder_tag" >/dev/null 2>&1; then
  have_builder=1
fi

if ((no_cache || rebuild_builder || !have_builder)); then
  step "Building the builder image $builder_tag (compiles wxWidgets on the first run)"
  build=("${docker_cmd[@]}" build --file "$root/packaging/builder.Dockerfile" --tag "$builder_tag")
  ((no_cache)) && build+=(--no-cache)
  build+=("${build_args[@]}" "$root")
  "${build[@]}"
else
  step "Reusing the builder image $builder_tag"
  note "Pass --rebuild-builder to build it again."
fi

# ----------------------------------------------------------- application -----

step "Building the AppImage on top of $builder_tag"
build=("${docker_cmd[@]}" build --file "$root/packaging/appimage.Dockerfile" --tag "$tag")
((no_cache)) && build+=(--no-cache)
build+=(--build-arg "BUILDER_IMAGE=$builder_tag")
build+=("${build_args[@]}" "$root")
"${build[@]}"

# --------------------------------------------------------------- extract -----

step "Copying the AppImage into $out_dir"
mkdir -p "$out_dir"
# Run as the invoking user so the file is not left owned by root.
"${docker_cmd[@]}" run --rm \
  --user "$(id -u):$(id -g)" \
  --volume "$out_dir:/out" \
  "$tag"

# The builder image is deliberately left in place: it is what makes the next
# build fast. Only the application image is disposable.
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
note "Builder image $builder_tag was kept and will be reused."
