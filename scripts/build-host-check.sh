#!/bin/bash
# build-host-check.sh [label] [bridge]: builds host-check against a bridge (default ../wclap-bridge) and prints its path
set -euo pipefail
forge=$(cd "$(dirname "$0")/.." && pwd)
build=$forge/build/host-check-${1:-ours}
bridge=$(cd "${2:-${WCLAP_BRIDGE:-$forge/../wclap-bridge}}" && pwd)
# shellcheck disable=SC2086
[ -f "$build/build.ninja" ] || cmake -S "$forge/tools/host-check" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DWCLAP_BRIDGE="$bridge" ${WASMTIME_CMAKE_ARGS:-} >&2
ninja -C "$build" host-check >&2
echo "$build/host-check"
