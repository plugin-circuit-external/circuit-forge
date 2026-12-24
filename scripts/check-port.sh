#!/bin/bash
# check-port.sh <bundle.wclap>: everything a port has to pass, one line per check, exit code 0 if all passed.
#   WCLAP_BRIDGE            our bridge (default ../wclap-bridge), has to pass
#   WCLAP_BRIDGE_UPSTREAM   the original WebCLAP/wclap-bridge, optional: only reported while it has no exceptions support
# Screenshots and logs go to build/checks/<name>/.
set -uo pipefail
forge=$(cd "$(dirname "$0")/.." && pwd)
bundle=$(cd "$1" && pwd) || exit 2
out=$forge/build/checks/$(basename "$bundle" .wclap)
rm -rf "$out" && mkdir -p "$out"
failed=0
for bin in "$forge"/.toolchains/emsdk-7.0.0/node/*/bin; do PATH=$bin:$PATH; done # the pinned Node, not the system's

# native <label> <bridge>: builds host-check against a bridge once, runs it with a home folder of its own
native() {
    local build=$forge/build/host-check-$1
    [ -f "$build/build.ninja" ] || cmake -S "$forge/tools/host-check" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DWCLAP_BRIDGE="$2" ${WASMTIME_CMAKE_ARGS:-} >"$out/host-check-$1-build.log" 2>&1
    ninja -C "$build" host-check >>"$out/host-check-$1-build.log" 2>&1 || { echo "can't build host-check"; return 1; }
    mkdir -p "$out/home"
    HOME=$out/home perl -e 'alarm 120; exec @ARGV' "$build/host-check" "$bundle" >"$out/host-check-$1.log" 2>&1
}

echo "== module"
python3 "$forge/tools/check-module.py" "$bundle" || failed=1

echo "== native host"
native ours "$(cd "${WCLAP_BRIDGE:-$forge/../wclap-bridge}" && pwd)" || failed=1
grep -E '^(ok  |FAIL) ' "$out/host-check-ours.log" || { echo "FAIL crashed or timed out, see $out"; failed=1; }
HOME=$out/home perl -e 'alarm 240; exec @ARGV' "$forge/build/host-check-ours/host-check" --realtime "$bundle" \
    >"$out/realtime.log" 2>&1 || failed=1
echo "== real time, main thread busy"
grep -E '^(ok  |FAIL) ' "$out/realtime.log" || { echo "FAIL crashed or timed out, see $out"; failed=1; }
plugins=$(grep -E '^(ok  |FAIL) ' "$out/host-check-ours.log" | grep -vc 'peak memory')

if [ -n "${WCLAP_BRIDGE_UPSTREAM:-}" ]; then
    echo "== original bridge"
    if native upstream "$WCLAP_BRIDGE_UPSTREAM"; then echo "ok   runs"
    elif grep -qE 'exceptions? (proposal|refs)' "$out/host-check-upstream.log"; then echo "note needs exceptions, which it doesn't support yet"
    else grep FAIL "$out/host-check-upstream.log" || echo "FAIL crashed or timed out, see $out"; failed=1; fi
fi

echo "== web page without isolation"
[ -d "$forge/tools/web-check/node_modules" ] || npm --prefix "$forge/tools/web-check" install --silent
PLUGINS=$plugins node "$forge/tools/web-check/check.mjs" "$bundle" "$out" || failed=1

[ $failed = 0 ] && echo "PASS $(basename "$bundle")" || echo "FAIL $(basename "$bundle")"
exit $failed
