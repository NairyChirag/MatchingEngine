#!/usr/bin/env bash
# Request-to-response latency over loopback at fixed arrival rates, in both
# journal modes. Runs one configuration at a time, or they would disturb each
# other. A fresh server and journal for each.
# usage: wire_to_wire.sh BIN_DIR [SECONDS] [RATES] [SERVER_OPTIONS]
set -euo pipefail
bin=$1 seconds=${2:-5} rates=${3:-"10000 50000 100000 200000"}
options=${4:-"--spin --cpus=0,2,4,6"}
dir=$(mktemp -d "${ME_BENCH_DIR:-$HOME}/me-bench-XXXXXX") # a real disk, not tmpfs
server=
trap '[[ -n $server ]] && kill "$server" 2>/dev/null; rm -rf "$dir"' EXIT
for mode in async sync; do
    for rate in $rates; do
        # shellcheck disable=SC2086
        "$bin/src/server/me_server" --port=0 --journal="$dir/j" --durability=$mode $options \
            >"$dir/out" 2>&1 &
        server=$!
        for _ in {1..200}; do grep -q listening "$dir/out" && break; sleep 0.05; done
        port=$(sed -n 's/^listening on .*:\([0-9]*\) .*/\1/p' "$dir/out")
        echo "== $mode, $rate/s"
        "$bin/tools/loadgen" --port="$port" --rate="$rate" --seconds="$seconds" --cpus=8,10 || true
        kill "$server"
        wait "$server" || true
        server=
        rm -f "$dir/j"
    done
done
