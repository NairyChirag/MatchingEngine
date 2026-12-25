#!/usr/bin/env bash
# Runs two core_counters binaries in turn, so that drift in the machine's speed
# hits both alike. usage: compare.sh OLD NEW [ROUNDS] [SCENARIOS] [CPU]
set -euo pipefail
old=$1 new=$2 rounds=${3:-3} scenarios=${4:-"default deep"} cpu=${5:-4}
for scenario in $scenarios; do
    for ((i = 0; i < rounds; ++i)); do
        echo "old $("$old" --cpu="$cpu" --runs=7 --scenario="$scenario")"
        echo "new $("$new" --cpu="$cpu" --runs=7 --scenario="$scenario")"
    done
done | sort -k3,3 -k1,1r -s
