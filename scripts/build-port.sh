#!/bin/bash
# build-port.sh <port checkout> [bundle name]: build a port into build/bundles/<name>.wclap
#
# A port has wclap/CMakeLists.txt, which builds module.wasm with the threaded toolchain and, if it calls
# circuit_forge_editor(), circuit_forge_dpf_editor(), circuit_forge_iplug_editor(), circuit_forge_gin_editor(), circuit_forge_vst3_editor(),
# circuit_forge_nih_editor() or circuit_forge_rust_editor(), ui/ with Emscripten. A port whose module comes from its own build system has wclap/module.sh instead for that half: it gets the build folder and the bundle folder to fill.
# A port with several bundles is built once for each: wclap/CMakeLists.txt finds the name in CIRCUIT_FORGE_BUNDLE.
set -euo pipefail
forge=$(cd "$(dirname "$0")/.." && pwd)
port=$(cd "$1" && pwd)
name=${2:-$(basename "$port")}
build=$forge/build/$name
bundle=$forge/build/bundles/$name.wclap
tools=$forge/.toolchains
jobs=${JOBS:-6}
export CIRCUIT_FORGE=$forge WASI_SDK_PREFIX=${WASI_SDK_PREFIX:-$tools/wasi-sdk-34} JOBS=$jobs CARGO_BUILD_JOBS=$jobs
rm -rf "$bundle" && mkdir -p "$bundle"

if grep -Eq '^ *circuit_forge_(nih|rust)_(module|editor)\(' "$port/wclap/CMakeLists.txt"; then "$forge/scripts/fetch-rust.sh"; fi
if grep -Eq '^ *circuit_forge_vst3_(module|editor)\(' "$port/wclap/CMakeLists.txt"; then "$forge/scripts/fetch-vst3.sh"; fi

merge() { # a port with several bundles may have an editor for some and circuit_forge_page() for the others
    local built
    for built in "$1"/*.wclap; do if [ -d "$built" ]; then cp -R "$built/." "$bundle/"; fi; done
}

if [ -x "$port/wclap/module.sh" ]; then
    "$port/wclap/module.sh" "$build-module" "$bundle"
else
    cmake -S "$port/wclap" -B "$build-module" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCIRCUIT_FORGE="$forge" \
        -DCIRCUIT_FORGE_BUNDLE="$name" \
        -DCMAKE_TOOLCHAIN_FILE="$forge/cmake/toolchain-threaded.cmake"
    ninja -C "$build-module" -j"$jobs"
    merge "$build-module"
fi

if grep -Eq '^ *circuit_forge_((dpf|nih|rust|iplug|vst3|gin)_)?editor\(' "$port/wclap/CMakeLists.txt"; then
    # shellcheck disable=SC1091
    . "$tools/emsdk-7.0.0/emsdk_env.sh" >/dev/null 2>&1
    emcmake cmake -S "$port/wclap" -B "$build-editor" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCIRCUIT_FORGE="$forge" \
        -DCIRCUIT_FORGE_BUNDLE="$name"
    ninja -C "$build-editor" -j"$jobs"
    merge "$build-editor"
fi
echo "$bundle"
