#!/usr/bin/env bash
# Replays journals and compares the output hashes with the recorded ones, so
# any change in output between builds, compilers or commits is caught.
# usage: check.sh TOOLS_DIR [--update]
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
tools=$1
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
"$tools/genjournal" --seed=7 --commands=200000 --prefill=5000 "$dir/large.journal"
actual=$(
    "$tools/replay" --engine=both "$here/small.journal"
    "$tools/replay" --engine=both "$dir/large.journal"
)
if [[ ${2:-} == --update ]]; then
    echo "$actual" >"$here/expected.txt"
else
    diff <(echo "$actual") "$here/expected.txt" && echo "replay output unchanged"
fi
