#!/bin/bash
# fetch-toolchains.sh [dir]: download everything the kit builds with, pinned, into .toolchains (or dir). About 3 GB.
# What is already there stays; delete a folder to fetch it again. macOS and Linux, needs git, curl and python3.
set -euo pipefail
forge=$(cd "$(dirname "$0")/.." && pwd)
dir=${1:-$forge/.toolchains}
mkdir -p "$dir"
dir=$(cd "$dir" && pwd)
work=$(mktemp -d "$dir/.fetch.XXXXXX")
trap 'rm -rf "$work"' EXIT

sha256() { if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }

# download <url> <sha256> <file>
download() {
    curl -fsSL --retry 3 -o "$3" "$1"
    local actual; actual=$(sha256 "$3")
    [ "$actual" = "$2" ] || { echo "checksum mismatch: $1 has $actual" >&2; exit 1; }
}

# checkout <url> <tag> <commit> <folder>
checkout() {
    local try
    for try in 1 2 3; do
        git -c advice.detachedHead=false clone -q --depth 1 --branch "$2" "$1" "$4" && break
        rm -rf "$4"
        [ $try = 3 ] && exit 1
        sleep 5
    done
    local actual; actual=$(git -C "$4" rev-parse HEAD)
    [ "$actual" = "$3" ] || { echo "$1 $2 is $actual, not $3" >&2; exit 1; }
}

wasi_sdk() {
    local platform hash
    case "$(uname -s)-$(uname -m)" in
        Darwin-arm64)  platform=arm64-macos;  hash=9c59398106b417f8f14913380fdf0097a8cc0ff4af9eb3ce0065a859e88d49e9 ;;
        Darwin-x86_64) platform=x86_64-macos; hash=87d27fa8adc68dee59bfbf2e22a6d34ef717c34d6bf1d8af2a56fc929d9ce0eb ;;
        Linux-aarch64) platform=arm64-linux;  hash=f7e243dff54d60bcc576e94d6166b69f410f2500ae4a9ceef34315be10e77971 ;;
        Linux-x86_64)  platform=x86_64-linux; hash=b761e3a0721dbae9c09a0059e5fdb2bf917d1b4a8a7b430fb3b5aafb0984b2c4 ;;
        *) echo "no wasi-sdk for $(uname -s) $(uname -m)" >&2; exit 1 ;;
    esac
    download "https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-34/wasi-sdk-34.0-$platform.tar.gz" \
        "$hash" "$work/wasi-sdk.tar.gz"
    mkdir "$1"
    tar xzf "$work/wasi-sdk.tar.gz" -C "$1" --strip-components 1
}

emsdk() {
    checkout https://github.com/emscripten-core/emsdk 7.0.0 1693ce7359fc9694f198694f902a2cc061239b86 "$1"
    # emsdk writes absolute paths when it activates, so that happens in place (below)
    (cd "$1" && ./emsdk install 7.0.0 >"$work/emsdk.log" 2>&1) || { tail -20 "$work/emsdk.log" >&2; exit 1; }
}

juce() {
    checkout https://github.com/juce-framework/JUCE 8.0.18-security e929d107f59a7d14d826236bbe66fcc4ee46fdc8 "$1"
    git -C "$1" apply "$forge/patches/juce-8.0.18-wclap.patch"
    sha256 "$forge/patches/juce-8.0.18-wclap.patch" >"$1/.wclap-patch"
}

clap() {
    checkout https://github.com/free-audio/clap 1.2.10 195b42a004144fab0b3cf95e9c067187d15365b7 "$1"
}

fonts() {
    download https://registry.npmjs.org/dejavu-fonts-ttf/-/dejavu-fonts-ttf-2.37.3.tgz "$fonts_hash" "$work/fonts.tgz"
    mkdir "$1" "$work/fonts-package"
    tar xzf "$work/fonts.tgz" -C "$work/fonts-package"
    cp "$work/fonts-package/package/ttf/DejaVuSans.ttf" "$work/fonts-package/package/ttf/DejaVuSans-Bold.ttf" "$1"
    cp "$work/fonts-package/package/LICENSE" "$1/DejaVu-LICENSE"
}
fonts_hash=b7013ac58f9225250619db82cfb72e99c37ca8195f2b5a06a9e6a95bc5e1c84a

# fetch <function> <folder>: into a temporary folder first, so an interrupted run leaves nothing half done
fetch() {
    [ -e "$dir/$2" ] && { echo "have    $2"; return; }
    "$1" "$work/$2"
    mv "$work/$2" "$dir/$2"
    echo "fetched $2"
}

# Our JUCE patch changes with the kit: apply the current one to a copy that has an older one.
juce_patch=$(sha256 "$forge/patches/juce-8.0.18-wclap.patch")
if [ -d "$dir/juce-8.0.18" ] && [ "$(cat "$dir/juce-8.0.18/.wclap-patch" 2>/dev/null)" != "$juce_patch" ]; then
    git -C "$dir/juce-8.0.18" checkout -q -- . && git -C "$dir/juce-8.0.18" clean -qfd
    git -C "$dir/juce-8.0.18" apply "$forge/patches/juce-8.0.18-wclap.patch"
    echo "$juce_patch" >"$dir/juce-8.0.18/.wclap-patch"
    echo "patched juce-8.0.18 again"
fi

fetch wasi_sdk wasi-sdk-34 & jobs=($!)
fetch emsdk emsdk-7.0.0 & jobs+=($!)
fetch juce juce-8.0.18 & jobs+=($!)
fetch clap clap-1.2.10 & jobs+=($!)
fetch fonts fonts & jobs+=($!)
failed=0
for job in "${jobs[@]}"; do wait "$job" || failed=1; done
[ $failed = 0 ] || { echo "some downloads failed, run this again" >&2; exit 1; }
(cd "$dir/emsdk-7.0.0" && ./emsdk activate 7.0.0 >/dev/null 2>&1)
