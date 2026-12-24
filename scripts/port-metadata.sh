#!/bin/bash
# port-metadata.sh <port checkout> [bundle name] [version]: writes metadata.json and THIRD-PARTY.txt into the bundle that
# build-port.sh made. The plugins come from the module itself, the rest from the build and wclap/port.toml: see
# port-metadata.py and schema/webclap-metadata.schema.json.
set -euo pipefail
forge=$(cd "$(dirname "$0")/.." && pwd)
port=$(cd "$1" && pwd)
name=${2:-$(basename "$port")}
work=$forge/build/metadata/$name
mkdir -p "$work/home"
check=$("$forge/scripts/build-host-check.sh" 2>"$work/build.log") || { cat "$work/build.log" >&2; exit 1; }
# A module may print before the list
HOME=$work/home "$check" --list "$forge/build/bundles/$name.wclap" 2>"$work/list.log" | sed -n '/^\[$/,$p' >"$work/plugins.json"
[ -s "$work/plugins.json" ] || { echo "can't list the plugins:" >&2; cat "$work/list.log" >&2; exit 1; }
python=(python3)
if ! python3 -c 'import jsonschema, tomllib' 2>/dev/null; then python=(uv run -q --with jsonschema python3); fi
"${python[@]}" "$forge/scripts/port-metadata.py" "$port" "$name" "$work/plugins.json" ${3:+"$3"}
