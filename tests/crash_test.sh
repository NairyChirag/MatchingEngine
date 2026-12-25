#!/usr/bin/env bash
# Kills the server at random moments under load, restarts it on the same
# journal and checks that the rebuilt book equals a replay through the
# reference book. In sync mode it also checks that no command a client saw
# answered is missing.
#
# This does NOT simulate power loss: the kernel survives a killed process and
# still writes out its page cache.
#
# usage: crash_test.sh BIN_DIR [ROUNDS] [SEED]
set -euo pipefail
bin=$1 rounds=${2:-10} RANDOM=${3:-1}
dir=$(mktemp -d)
server=
trap '[[ -n $server ]] && kill -9 "$server" 2>/dev/null; rm -rf "$dir"' EXIT
field() { sed -n "s/.*[ ]*$1=\([^ ]*\).*/\1/p" <<<"$2" | head -1; }

for mode in async sync; do
    journal=$dir/$mode.journal
    previous=0
    for ((round = 1; round <= rounds; ++round)); do
        "$bin/src/server/me_server" --port=0 --journal="$journal" --durability=$mode \
            --capacity=200000 >"$dir/out" 2>&1 &
        server=$!
        for _ in {1..200}; do grep -q listening "$dir/out" && break; sleep 0.05; done
        port=$(sed -n 's/^listening on .*:\([0-9]*\) .*/\1/p' "$dir/out")
        [[ -n $port ]] || { cat "$dir/out"; exit 1; }
        first=$((round * 10000000))
        "$bin/tools/loadgen" --port="$port" --rate=50000 --seconds=20 --seed=$round \
            --first-id=$first --ignore-disconnect >"$dir/load" 2>&1 &
        load=$!
        sleep "$((RANDOM % 2)).$((RANDOM % 900 + 100))"
        kill -9 "$server"
        wait "$server" 2>/dev/null || true
        server=
        wait "$load"
        seen=$(field last_command "$(cat "$dir/load")")

        # Reads the journal as the crash left it, through both engines.
        replay=$("$bin/tools/replay" --engine=both "$journal")
        commands=$(field commands "$replay")
        expected=$(field book "$(grep engine=ref <<<"$replay")")

        # The real restart, which also cuts off any torn tail.
        "$bin/src/server/me_server" --port=0 --journal="$journal" --durability=$mode \
            --capacity=200000 >"$dir/out" 2>&1 &
        server=$!
        for _ in {1..200}; do grep -q listening "$dir/out" && break; sleep 0.05; done
        kill -TERM "$server"
        wait "$server"
        server=
        recovered=$(grep '^recovered' "$dir/out")
        lost=$((seen > commands ? seen - commands : 0))
        echo "$mode round $round: commands=$commands torn=$(field torn "$replay")" \
             "answered_but_lost=$lost book=$expected"
        [[ $(field commands "$recovered") == "$commands" ]] || { echo "FAIL: count: $recovered"; exit 1; }
        [[ $(field book "$recovered") == "$expected" ]] || { echo "FAIL: book: $recovered"; exit 1; }
        [[ $commands -gt $previous ]] || { echo "FAIL: no progress"; exit 1; }
        [[ $mode == async || $lost == 0 ]] || { echo "FAIL: sync mode lost commands"; exit 1; }
        previous=$commands
    done
done
echo "crash test passed"
