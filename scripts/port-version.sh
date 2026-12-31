#!/bin/bash
# port-version.sh <port checkout> [url of the original]: prints version=<x>.webclap for a release
#
# <x> is the last tag of the original that the port contains, without a leading v (the originals' own workflows often
# release on tags with one). If the original has no tags, the version in wclap/CMakeLists.txt. A version in wclap/port.toml comes
# before both, for a port of a commit that is newer than the last tag and declares a version of its own. A second release of the same
# version gets .webclap.2 and so on.
set -euo pipefail
cd "$1"
# --force: originals move tags such as "Nightly", and git refuses to update those otherwise, which -q hides
if [ -n "${2:-}" ]; then git fetch -q --force --filter=blob:none --no-recurse-submodules --tags "$2"; fi
version=$(sed -nE '/^\[/q; s/^version *= *"([^"]+)".*/\1/p' wclap/port.toml 2>/dev/null || true)
[ -n "$version" ] \
    || version=$(git describe --tags --abbrev=0 --exclude '*.webclap*' 2>/dev/null) \
    || version=$(sed -nE 's/^ *project *\(.*VERSION +([0-9.]+).*/\1/p' wclap/CMakeLists.txt | head -1)
[ -n "$version" ] || { echo "no tag and no version in wclap/CMakeLists.txt" >&2; exit 1; }
version=${version#v}.webclap
last=$version number=1
while git rev-parse -q --verify "refs/tags/$last" >/dev/null; do number=$((number + 1)) last=$version.$number; done
echo "version=$last"
