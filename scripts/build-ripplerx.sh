#!/bin/bash
# build-ripplerx.sh <threaded|editor|single>: configure and build one variant of ../ripplerx into build/ripplerx-<variant>
set -e
forge=$(cd "$(dirname "$0")/.." && pwd); variant=$1; build=$forge/build/ripplerx-$variant
args=(-S "$forge/../ripplerx/wclap" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release
      -DCIRCUIT_FORGE_CLAP="$forge/../six-sines/libs/clap-libs/clap/include")
if [ "$variant" = editor ]; then
    . "$forge/.toolchains/emsdk-7.0.0/emsdk_env.sh" >/dev/null 2>&1
    emcmake cmake "${args[@]}"
else
    cmake "${args[@]}" -DCMAKE_TOOLCHAIN_FILE="$forge/cmake/toolchain-$variant.cmake" \
        -DWASI_SDK_PREFIX="$forge/.toolchains/wasi-sdk-34"
fi
ninja -C "$build" -j5
