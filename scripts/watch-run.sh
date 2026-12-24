#!/bin/bash
# watch-run.sh <owner/repository> <run id> [tries]: waits for a workflow run. Repeats the jobs GitHub dropped because it had no
# machine for them, up to 10 times; a job that ran and failed is never repeated. Exit code 0 if the run passed.
set -uo pipefail
repository=$1 run=$2 tries=${3:-10}
get() { gh run view "$run" -R "$repository" --json "$1" -q "$2"; }
while :; do
    until [ "$(get status .status 2>/dev/null)" = completed ]; do sleep 30; done
    [ "$(get conclusion .conclusion)" = success ] && { echo "ok   $repository $run"; exit 0; }
    # A dropped job has no steps
    dropped=$(get jobs '[.jobs[] | select(.conclusion == "cancelled" and (.steps | length) == 0) | .name] | join(", ")')
    failed=$(get jobs '[.jobs[] | select(.conclusion == "failure" or (.conclusion == "cancelled" and (.steps | length) > 0)) | .name] | join(", ")')
    [ -n "$failed" ] && { echo "FAIL $repository $run: $failed"; exit 1; }
    [ -n "$dropped" ] && [ "$tries" -gt 0 ] || { echo "FAIL $repository $run: ${dropped:-cancelled}, no machine"; exit 1; }
    echo "note no machine for $dropped, again ($tries tries left)"
    tries=$((tries - 1))
    gh run rerun "$run" -R "$repository" --failed || exit 1
    sleep 30
done
