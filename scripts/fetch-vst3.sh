#!/bin/bash
# fetch-vst3.sh: Steinberg's plugin SDK 3.8.0 (MIT) with VSTGUI 4.15 (BSD-3-Clause) and the kit's patch, for ports that use
# cmake/circuit-forge-vst3.cmake. Older SDKs are under GPL-3.0 or a signed agreement: don't use a plugin's own. It goes to
# CIRCUIT_FORGE_VST3 (default .vst3sdk in the kit). build-port.sh runs it for ports that need it.
set -euo pipefail
forge=$(cd "$(dirname "$0")/.." && pwd)
sdk=${CIRCUIT_FORGE_VST3:-$forge/.vst3sdk}
patch=$forge/patches/vst3sdk-3.8.0-wclap.patch
mark=$(shasum -a 256 "$forge/scripts/fetch-vst3.sh" "$patch" | cut -d' ' -f1 | tr '\n' ' ')
[ "$(cat "$sdk/.wclap" 2>/dev/null)" = "$mark" ] && exit 0

new=$sdk.new
rm -rf "$new" && mkdir -p "$new"
checkout() { # <repository> <commit> <folder>
    git init -q "$new/$3"
    git -C "$new/$3" config core.autocrlf false
    git -C "$new/$3" fetch -q --depth 1 "https://github.com/steinbergmedia/$1" "$2"
    git -C "$new/$3" checkout -q FETCH_HEAD
    rm -rf "$new/$3/.git" # one folder: the patch goes over all four
}
checkout vst3_base 3d2e82f8e6bff59c1d8b7a27491a29c2286b5206 base
checkout vst3_pluginterfaces 31d6eeba6daaa3e2a8bfbe3e7a90ca0b7fbfbc1c pluginterfaces
checkout vst3_public_sdk a3911a4615dabbfdfd9d181ee26b05c70c289a95 public.sdk
checkout vstgui 76823bdbe286e4bdb9f79ab8986af5ce7202336c vstgui4
patch -d "$new" -p1 --quiet --no-backup-if-mismatch <"$patch"
echo -n "$mark" >"$new/.wclap"
rm -rf "$sdk" && mv "$new" "$sdk"
echo "fetched the plugin SDK 3.8.0"
