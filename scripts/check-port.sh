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
# port-metadata.sh puts it there: the state of a plugin that is silent without one
state=$forge/build/metadata/$(basename "$bundle" .wclap)/check-state
if [ -f "$state" ]; then export CHECK_STATE=$state; else unset CHECK_STATE; fi
# random_start: it starts with other values each time, so that state isn't for a silent plugin
if [ -f "${state%-state}-random" ]; then export CHECK_RANDOM=1; else unset CHECK_RANDOM; fi
# the key it plays, if that isn't 60, the keys to type into an editor that has nothing to drag, and where to click before dragging
note=${state%-state}-note keys=${state%-state}-keys click=${state%-state}-click
if [ -f "$note" ]; then export CHECK_NOTE=$(cat "$note"); else unset CHECK_NOTE; fi
if [ -f "$keys" ]; then export CHECK_KEYS=$(cat "$keys"); else unset CHECK_KEYS; fi
if [ -f "$click" ]; then export CHECK_CLICK=$(cat "$click"); else unset CHECK_CLICK; fi
for bin in "$forge"/.toolchains/emsdk-7.0.0/node/*/bin; do PATH=$bin:$PATH; done # the pinned Node, not the system's

# native <label> <bridge>: builds host-check against a bridge once, runs it with a home folder of its own
native() {
    local check
    check=$("$forge/scripts/build-host-check.sh" "$1" "$2" 2>"$out/host-check-$1-build.log") || { echo "can't build host-check"; return 1; }
    mkdir -p "$out/home"
    HOME=$out/home perl -e 'alarm 120; exec @ARGV' "$check" "$bundle" >"$out/host-check-$1.log" 2>&1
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
# Firefox has no WebGL on Linux without a display, not even headless
display=()
if [ "$(uname)" = Linux ] && [ -z "${DISPLAY:-}" ]; then display=(xvfb-run -a -s "-screen 0 2700x1700x24"); fi
PLUGINS=$plugins ${display[@]+"${display[@]}"} node "$forge/tools/web-check/check.mjs" "$bundle" "$out" || failed=1

[ $failed = 0 ] && echo "PASS $(basename "$bundle")" || echo "FAIL $(basename "$bundle")"
exit $failed
