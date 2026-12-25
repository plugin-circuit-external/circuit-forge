#!/bin/bash
# fetch-rust.sh: the pinned Rust for NIH-plug ports, with the targets of both halves. It goes to CIRCUIT_FORGE_RUST (default .rust
# in the kit) and leaves a Rust of your own alone. build-port.sh runs it for ports that need it.
set -euo pipefail
version=1.94.1
rustup=1.28.2
targets=(wasm32-wasip1-threads wasm32-unknown-emscripten)
forge=$(cd "$(dirname "$0")/.." && pwd)
rust=${CIRCUIT_FORGE_RUST:-$forge/.rust}

complete=1
for target in "${targets[@]}"; do compgen -G "$rust/rustup/toolchains/$version-*/lib/rustlib/$target" >/dev/null || complete=0; done
[ $complete = 1 ] && exit 0

case "$(uname -sm)" in
    "Darwin arm64") host=aarch64-apple-darwin sum=20ef5516c31b1ac2290084199ba77dbbcaa1406c45c1d978ca68558ef5964ef5 ;;
    "Linux x86_64") host=x86_64-unknown-linux-gnu sum=20a06e644b0d9bd2fbdbfd52d42540bdde820ea7df86e92e533c073da0cdd43c ;;
    *) echo "no pinned Rust for $(uname -sm)" >&2; exit 1 ;;
esac
mkdir -p "$rust"
init=$rust/rustup-init
curl -fsSL --retry 3 -o "$init" "https://static.rust-lang.org/rustup/archive/$rustup/$host/rustup-init"
echo "$sum  $init" | shasum -a 256 -c - >/dev/null
chmod +x "$init"
export RUSTUP_HOME=$rust/rustup CARGO_HOME=$rust/cargo RUSTUP_INIT_SKIP_PATH_CHECK=yes
"$init" -y -q --no-modify-path --profile minimal --default-toolchain "$version" "${targets[@]/#/--target=}"
rm "$init"
