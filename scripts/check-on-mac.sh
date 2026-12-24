#!/bin/bash
# check-on-mac.sh <owner/repository> [run id]: checks the bundles of a port's CI run, or of its latest release, in WebKit on this
# Mac, beside Chromium for comparison. For JUCE's OpenGL editors, which WebKit on Linux can't draw.
set -euo pipefail
forge=$(cd "$(dirname "$0")/.." && pwd)
[ "$(uname)" = Darwin ] || { echo "check-on-mac: this isn't a Mac"; exit 2; }
work=$(mktemp -d) failed=0
trap 'rm -rf "$work"' EXIT
if [ -n "${2:-}" ]; then gh run download "$2" -R "$1" -n release -D "$work"; else gh release download -R "$1" -D "$work" -p '*.tar.gz'; fi
for archive in "$work"/*.tar.gz; do tar xzf "$archive" -C "$work"; done
for bin in "$forge"/.toolchains/emsdk-7.0.0/node/*/bin; do PATH=$bin:$PATH; done # the pinned Node, not the system's
[ -d "$forge/tools/web-check/node_modules" ] || npm --prefix "$forge/tools/web-check" ci --silent
for bundle in "$work"/*.wclap; do
    name=$(basename "$bundle" .wclap)
    echo "== $name"
    plugins=$(python3 -c 'import json, sys; print(len(json.load(open(sys.argv[1]))["plugins"]))' "$bundle/metadata.json")
    BROWSERS="webkit chromium" PLUGINS=$plugins node "$forge/tools/web-check/check.mjs" "$bundle" "$forge/build/checks/$name-mac" || failed=1
done
[ $failed = 0 ] && echo "PASS $1" || echo "FAIL $1"
exit $failed
