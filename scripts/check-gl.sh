#!/bin/bash
# check-gl.sh: build tools/gl-check and look at it in Chromium, WebKit and Firefox. For changes to the kit's OpenGL support
# (modules/wclap_juce/juce_opengl_wclap.cpp). Needs tools/web-check's node modules, as check-port.sh.
set -euo pipefail
forge=$(cd "$(dirname "$0")/.." && pwd)
# shellcheck disable=SC1091
. "$forge/.toolchains/emsdk-7.0.0/emsdk_env.sh" >/dev/null 2>&1
emcmake cmake -S "$forge/tools/gl-check" -B "$forge/build/gl-check" -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
ninja -C "$forge/build/gl-check" -j"${JOBS:-6}"
node "$forge/tools/gl-check/check.mjs" "$forge/build/gl-check/bundle" "$forge/build/checks/gl"
