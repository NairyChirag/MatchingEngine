# Matching engine

A limit order book and matching engine in C++20: the core of an exchange. It takes orders over TCP, matches them by price-time priority, publishes trades and market data, and can be replayed exactly from its journal.

- **27 million commands per second** on one core for the default order flow, 2.7 times the `std::map` version
- **No allocation, lock or system call** on the matching thread after startup (busy-wait mode)
- **Zero differences** from a simple reference book over 10 million random commands
- **Deterministic:** the same journal gives the same output bytes with GCC and Clang

Measured under WSL2 on a desktop PC; see [the benchmarks](docs/BENCHMARKS.md) for the method and its limits.

## Architecture

```text
  clients (TCP)
      |
      v
 [gateway]   epoll, decode, number the commands. Owns every socket.
      |        \
      | SPSC    \ SPSC
      v          v
 [matching]     [journal]   append, fdatasync in batches
      | SPSC        | durable sequence number (atomic)
      v             v
 [publisher]   encode, send, market data. Never waits for a client.
```

Every arrow between threads is a hand-written single-producer, single-consumer ring. Two more carry session messages between gateway and publisher.

The book is a flat array of price levels with a hierarchical bitmap over it, orders in a fixed pool linked by 32-bit indexes, and an open-addressing hash map with backward-shift deletion.

## Build and run

On Ubuntu 26.04 (older releases have no `libhdr-histogram-dev` package; there, build [HdrHistogram_c](https://github.com/HdrHistogram/HdrHistogram_c) from source first):

```sh
sudo apt install build-essential cmake ninja-build clang libgtest-dev libbenchmark-dev libhdr-histogram-dev
cmake --preset release && cmake --build --preset release
ctest --preset release -j8
```

In three terminals:

```sh
build/release/src/server/me_server
build/release/tools/loadgen --rate=50000 --seconds=30
build/release/tools/bookview
```

```text
symbol 1   updates 19873   trades 2318   volume 20447

       price    quantity  orders
       50007         488       8  ##############
       50006         494       8  ##############
       50005         342       7  ##########
       50004          89       4  ###
       50003         562       9  ################
       50002         856      13  ########################
      ------  spread 4  ------
       49998          27       1  #
       49997         515      12  ###############
       49996         511      12  ###############
       49995         869      16  ########################
       49994         644      13  ##################
       49993         761      17  ######################

last trades
  buy  4 @ 50002
  sell 3 @ 49998
  buy  16 @ 50002
  buy  6 @ 50001
  sell 4 @ 49998
```

## Latency

Request to response over loopback, median of three runs, in microseconds. Loopback has no real network latency.

| Mode | Rate /s | p50 | p99 | p99.9 |
| --- | --- | --- | --- | --- |
| async | 50,000 | 21 | 160 | 884 |
| async | 200,000 | 74 | 312 | 1,182 |
| sync | 50,000 | 2,026 | 6,152 | 9,413 |
| sync | 200,000 | 2,200 | 6,959 | 9,560 |

Core only: p50 60 ns, p99 190 ns per command, including about 20 ns for the timer. The tails are dominated by the virtual machine.

## Journal and durability

Commands are journaled, outputs are not: replaying rebuilds them. On startup the server replays its journal, cuts off a torn tail, and refuses to start if damage lies in the middle.

- `--durability=async` (default) answers at once. A crash can lose the latest commands even though clients saw them answered.
- `--durability=sync` answers only once the command is on disk.

```sh
build/release/tools/replay --engine=both engine.journal    # hash of all output, fast vs reference
build/release/tools/journal_inspect engine.journal
tests/crash_test.sh build/release                          # kill -9 under load, restart, compare
```

**The crash test does not simulate power loss.** A killed process leaves the kernel running, and the kernel still writes its cache to disk. Torn and damaged files are covered by unit tests instead.

## Testing

- Every rule and rejection reason has a named test, run against both books, with all invariants checked after each command
- Differential test: 10 million random commands, compared byte for byte; a failure is shrunk to a minimal input
- libFuzzer targets for the decoder and for command sequences: `cmake --preset fuzz` (needs Clang)
- Address, undefined behaviour and thread sanitizers: presets `asan-ubsan` and `tsan`

## Known limits

- **No authentication.** A client is whoever it says it is, so the server listens on 127.0.0.1 unless told otherwise.
- No risk checks, self-trade prevention, auctions or stop orders.
- Orders stay in the book when a client disconnects, and events it misses are not sent again.
- The journal grows forever and a restart replays all of it. There are no snapshots.
- One matching thread for all symbols, little-endian hosts only, Linux only.
- A client can fill the order pool, because there are no limits per client.

## Documents

[Spec](MATCHING_ENGINE_SPEC.md) · [Decisions](docs/DECISIONS.md) · [Protocol](docs/PROTOCOL.md) · [Benchmarks](docs/BENCHMARKS.md) · [Bugs](docs/BUGS.md) · [Interview questions](docs/INTERVIEW.md)
