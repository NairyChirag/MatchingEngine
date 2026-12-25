# Benchmarks

> **These numbers come from WSL2 on a desktop PC that was also running other programs.** The hypervisor can pause any thread at any time, which inflates p99 and above. Run them again on native Linux before quoting tail latency.

| | |
| --- | --- |
| CPU | AMD Ryzen 5 5600, 6 cores / 12 threads, 32 MB L3 |
| OS | Ubuntu 26.04.1 under WSL2, kernel 6.18.58.1 |
| Compiler | GCC 15.2.0, CMake Release (`-O3`), no `-march=native` |
| Pinning | inside the VM only; the host still moves virtual CPUs around |
| Frequency governor | not visible from WSL |
| Commit | core: `12053d4`; wire to wire: the same engine code |

## Order flow

[tools/flow.h](../tools/flow.h) builds one million commands from a fixed seed before timing starts.

| Scenario | Resting orders at the start | Mix |
| --- | --- | --- |
| default | 20,000 | 45% passive, 45% cancel, 10% crossing |
| deep | 500,000 | the same |
| sparse | 500, on levels 499 ticks apart | the same |
| sweep | 20,000 | 95% passive, 5% large crossing orders |

## Core throughput

One thread, commands already in memory, best-quality (quietest) run. Median ns per command of 9 passes.

`build/release/bench/core_counters --cpu=4 --runs=9 --reference --prefetch`

| Scenario | Fast | Fast, with a backlog (prefetching) | Reference (`std::map`) | Fast vs reference |
| --- | --- | --- | --- | --- |
| default | **36.6 ns, 27 M/s** | 34.0 ns | 97.0 ns | 2.7x |
| deep | 142 ns | **56.6 ns** | 275 to 358 ns | about 2x, 5x or more with a backlog |
| sparse | 32.6 ns | 36.3 ns | 73.7 ns | 2.3x |
| sweep | 49.5 ns | 52.3 ns | 157.8 ns | 3.2x |

Runs while the host was busy were 1.5 to 3 times slower for both books. Cycle counts vary much less than time, so the experiments below compare cycles.

## Core latency per command

`build/release/bench/core_latency --cpu=4 --reference --scenario=default`

Nanoseconds. Each value **includes about 20 ns of timer overhead** (p50 of an empty measurement; p99 30 ns). The timer's resolution is about 10 ns.

| | p50 | p99 | p99.9 | max |
| --- | --- | --- | --- | --- |
| fast, all | 60 | 190 | 441 | 2,020,354 |
| fast, passive | 50 | 190 | 441 | 59,545 |
| fast, cancel | 70 | 180 | 431 | 2,020,354 |
| fast, crossing | 70 | 210 | 461 | 27,024 |
| reference, all | 120 | 220 | 381 | 63,026 |
| fast, deep book | 150 | 491 | 611 | 45,071 |
| fast, sparse book | 50 | 110 | 190 | 54,232 |
| fast, sweep, crossing only | 291 | 1,433 | 2,174 | 45,144 |

The engine makes no system calls and never allocates, so a 2 ms maximum is most likely the VM being paused. The reference's tail is as good as the fast book's here: the fast book wins on the typical command, and this machine cannot show a difference in the tail.

## Wire to wire over loopback

Request to response through the whole server. **Loopback has no real network latency.** Four connections, open loop, measured from the *intended* send time, so a stall is charged to every request it delayed. Median of three runs of 3 s, after 1 s of warm-up. No answer was missing.

`bench/wire_to_wire.sh build/release 3 "10000 50000 100000 200000"`

Microseconds:

| Mode | Rate /s | p50 | p99 | p99.9 | max | p99 of each run |
| --- | --- | --- | --- | --- | --- | --- |
| async | 10,000 | 26 | 348 | 1,546 | 3,273 | 187, 348, 2,226 |
| async | 50,000 | 21 | 160 | 884 | 1,690 | 114, 160, 34,570 |
| async | 100,000 | 41 | 299 | 1,308 | 3,328 | 171, 299, 8,561 |
| async | 200,000 | 74 | 312 | 1,182 | 2,327 | 207, 312, 1,574 |
| sync | 10,000 | 2,138 | 14,139 | 18,055 | 20,824 | 4,649, 14,139, 75,170 |
| sync | 50,000 | 2,026 | 6,152 | 9,413 | 11,067 | 4,063, 6,152, 14,991 |
| sync | 100,000 | 2,088 | 7,651 | 9,757 | 10,748 | 5,530, 7,651, 10,469 |
| sync | 200,000 | 2,200 | 6,959 | 9,560 | 10,691 | 4,157, 6,959, 16,286 |

- **The price of durability is about 2 ms at the median**, the time of an `fdatasync` on this virtual disk.
- Sync latency barely grows from 10,000 to 200,000 per second. That is group commit: commands that arrive during one sync share the next.
- The last column shows how much the tail depends on what the PC was doing. Trust the medians and not the tails.

## Targets

| Measure | Target | Measured |
| --- | --- | --- |
| Core throughput, default mix | 5 M/s | 27 M/s |
| Core latency, p99 | 1,000 ns | 190 ns, timer included |
| Allocations on the matching thread after startup | 0 | 0 (`allocation_test`) |
| Differences from the reference book | 0 | 0 in 10,000,002 commands (`differential_test`) |

## Optimisation log

Old and new binaries ran in turn (`bench/compare.sh`). Cycles per command, best run of each:

| # | Change | default | deep | Verdict |
| --- | --- | --- | --- | --- |
| 1 | 2 MiB pages for pool, map and levels | 208 → 188 | 767 → 649 | kept |
| 2 | Orders from 40 to 32 bytes | 187 → 185 | 656 → 610 | kept for the deep book |
| 3 | Hash slots from 16 to 8 bytes | 186 → 172 | 684 → 630 | kept |
| 4 | Cache the best price of each side | 183 → 160 | not measured | kept |
| 5 | Prefetch for queued commands | 157 → 146 | 583 → 246 | kept |
| 6 | Also prefetch the neighbours | 144 → 156 | 226 → 210 | **rejected** |
| 7 | `-march=native` | 150 → 144 | 546 → 514 | **rejected** |

1. **Huge pages.** The deep book had 2.2 data TLB misses per command. They fell to 1.5 with exactly the same instructions.
2. **Smaller orders.** No visible effect on the default flow. L2 misses on the deep book fell from 3.96 to 3.61.
3. **Smaller slots.** A 32-bit tag replaces the 64-bit key; a match is confirmed in the order, which is read next anyway.
4. **Cached best price.** I expected nothing, because the bitmap's top words are always in L1. But every command asks for both best prices to detect a change of the touch, and dropping those walks removed 29% of all instructions (356 to 254). The sweep flow gained 16%.
5. **Prefetching.** Below.
6. **Neighbours, the failure.** Unlinking an order writes to the orders before and after it, so fetching them early looked like an obvious third stage. It helped the deep book by 7%, but the extra work and mispredicted branches (1.55 to 1.65 per command) made the default flow 8% slower. The default flow is the target.
7. **`-march=native`.** 3 to 6% fewer cycles, for a binary that may crash on another CPU. `-DME_NATIVE=ON` is there for anyone who wants it.

### A mistake worth remembering

The first baseline said the fast book was 10 times faster than the reference. The reference was summing a whole level on every update, which is fine for an oracle and unfair in a benchmark. With running totals the honest factor was 2. The next run then said only 1.1, because the machine was still busy from the test suite. Hence the rules here: a fair baseline, two tools that agree, and old and new measured in turn.

## One optimisation in full: prefetching

**Observation.** With 500,000 resting orders a command took about 583 cycles but ran only 276 instructions. The CPU was mostly waiting: 3.2 L2 misses per command. A cancel names a random old order, so both its map slot and the order itself are usually out of cache, and the second address is not known until the first load returns.

**Hypothesis.** Under load, the next commands are already waiting in the ring. Starting their loads early lets several misses overlap instead of queueing one after the other.

**Change.** While handling command *i*, prefetch the map slot of command *i + 8*. For command *i + 4*, whose slot has arrived by now, read the slot and prefetch the order. Both are hints: a wrong guess costs a little time and changes nothing.

**Result.** 583 to 246 cycles on the deep book, 2.4 times fewer, although instructions rose from 276 to 327. The number of misses did not change (3.2); they just overlap. The default flow, which mostly fits in cache, gained 6%. The sparse and sweep flows got 6 to 11% slower.

**Limit.** It needs at least five waiting commands. An engine that keeps up has none, so this raises peak throughput and shortens recovery from a burst. It does not lower latency at a quiet moment.
