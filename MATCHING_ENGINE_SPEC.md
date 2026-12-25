# Order Matching Engine: Project Spec

This file is the source of truth for the project. Read all of it before writing code. If something here is wrong or ambiguous, say so and propose a change to this file instead of silently deviating.

## 1. What we are building

A low-latency limit order book and matching engine in C++20. It is the core of an exchange: it accepts orders over TCP, matches buyers with sellers by price-time priority, publishes trades and market data, and can be replayed exactly from its journal.

It is a portfolio project for trading firms and systems roles. The owner is a backend engineer who started in C++ but is rusty. Measured performance, provable correctness and explainability matter more than feature count.

### Goals

1. Correct price-time priority matching, checked against a simple reference implementation on millions of random commands.
2. Fully deterministic: the same input journal always gives byte-identical output.
3. No heap allocation, locks or system calls on the matching thread after startup.
4. Honest latency numbers: percentiles, with a documented method.

### Non-goals for v1

- Real exchange connectivity, real money, FIX protocol
- Authentication, risk checks, balances, settlement
- Auctions, hidden or iceberg orders, stop orders
- Replication or failover
- Kernel bypass networking
- A trading strategy or a web UI

## 2. Working rules for Claude Code

1. **One milestone at a time.** Finish it, meet every acceptance criterion, then stop. Do not start the next one until told to.
2. **Explain before coding.** At the start of a milestone, give a short design summary: the data structures, the tricky cases, and the alternatives rejected. Wait for a go-ahead.
3. **The owner must be able to defend every line in an interview.** Do not quiz during development. As you build, add likely interview questions to `docs/INTERVIEW.md`, without answers. When the owner says development is finished, run one quiz from that file and correct the answers. Explain C++ features the first time they appear (move semantics, memory ordering, `alignas` and so on).
4. **Correct first, then fast.** Every optimisation needs a benchmark before and after. If it does not help, revert it and record that too.
5. **Record decisions** in `docs/DECISIONS.md`: context, options, choice, consequence.
6. **Never weaken a test to make it pass.** If a test looks wrong, explain why and ask.
7. **Never invent numbers.** Benchmarks in the docs come from real runs, with the hardware and command recorded.
8. **Every bug found by fuzzing or differential testing** gets a regression test and an entry in `docs/BUGS.md`.
9. **Do not add dependencies** beyond the list in section 3 without asking.
10. Small commits, each building and passing tests.

## 3. Tech choices

| Area | Choice |
| --- | --- |
| Language | C++20, GCC and Clang both building with `-Wall -Wextra -Werror` |
| Build | CMake with presets: debug, release, asan-ubsan, tsan |
| Tests | GoogleTest, libFuzzer |
| Benchmarks | Google Benchmark, own load generator, HdrHistogram_c |
| Profiling | `perf`, flame graphs |
| Networking | POSIX sockets and `epoll`, no framework |
| CI | GitHub Actions |

**Must be written by hand:** order book, matching logic, order pool, hash map, ring buffer, protocol codec, journal.

**Platform:** Linux. WSL2 is fine for development, but take published latency numbers on native Linux because virtualisation adds noise and hardware counters may be unavailable.

## 4. Architecture

```text
  clients (TCP)
      |
      v
 [gateway thread]   epoll, decode, validate, assign command sequence number
      |        \
      | SPSC    \ SPSC
      v          v
 [matching      [journal thread]   append commands to disk, fsync in batches
  thread]            |
      | SPSC         | durable sequence number (atomic)
      v              v
 [publisher thread]  send events to clients, publish market data
```

- Each ring has exactly one producer and one consumer, so no locks are needed.
- The gateway assigns the sequence number and writes the same command to **both** rings. It checks both have space **before** writing to either, so they can never disagree.
- If a ring is full, the gateway stops reading from sockets and TCP pushes back on clients. Commands are never dropped.
- The matching thread owns all books. Nothing else touches them.
- The publisher must never block on a slow client. Each client has a bounded output buffer; a client that overflows it is disconnected.
- The gateway owns closing sockets. The publisher only asks it to, which avoids closing a file descriptor while it is in use.

### Layout

```text
src/core/       order book, matching, pool, hash map (no I/O, no threads)
src/ref/        simple reference book used as the test oracle
src/protocol/   message structs and codec
src/runtime/    SPSC ring, threads, pinning, journal
src/server/     gateway, publisher, main
tools/          load generator, replay, journal inspector
tests/  fuzz/  bench/  docs/
```

`src/core` must not depend on anything outside itself, so it can be tested and benchmarked alone.

## 5. Domain rules

### 5.1 Types

- **Prices are signed 64-bit integers in ticks. Never use floating point.**
- Quantities are unsigned 32-bit and must be above 0. Totals per price level are unsigned 64-bit.
- An order is identified by `(clientId, clientOrderId)`, packed into one 64-bit key.
- Each symbol has a config fixed at startup: ID, minimum price, maximum price. Orders outside the range are rejected.

### 5.2 Orders

| Type | Time in force | Behaviour |
| --- | --- | --- |
| Limit | GTC | Match what crosses, rest the remainder |
| Limit | IOC | Match what crosses, cancel the remainder |
| Limit | FOK | Fill completely right away, or cancel with no trades |
| Market | IOC | Match at any price, cancel the remainder |
| Market | FOK | Fill completely at any price, or cancel with no trades |

- Market + GTC is rejected.
- **Post-only** is a flag allowed on Limit GTC only. If the order would trade on arrival, reject it.
- FOK checks available quantity **before** changing anything in the book.

### 5.3 Matching

1. Best price first; at the same price, the oldest order first.
2. Trades happen at the **resting** order's price.
3. A command is processed completely before the next begins.

### 5.4 Cancel and modify

- Cancel removes the remaining quantity. Unknown or finished orders give a rejection, not a crash.
- Modify sets a new price and a new **total** quantity, which includes what has already filled. This stays correct when a fill crosses with the modify in flight.
- If the new total is at or below the filled quantity, the order is cancelled.
- **Priority is kept only if** the price is unchanged and the total does not increase. Otherwise the order goes to the back of the queue, and may trade immediately if the new price crosses.
- Modifying a post-only order to a price that would trade is rejected and the original order stays unchanged.

### 5.5 Clients

- A client logs in with a `clientId`. There is no authentication in v1; say so in the README.
- A second login for a connected `clientId` is rejected.
- Orders stay in the book when a client disconnects. Cancel-on-disconnect is a stretch goal.
- `clientOrderId` must not match a live order from the same client.

## 6. Order book design

Build two versions behind the same interface.

### 6.1 Reference book (`src/ref`)

`std::map` of price to `std::list` of orders, plus `std::unordered_map` for lookup. Obvious and easy to check by reading. It is the oracle for tests and the baseline for benchmarks.

### 6.2 Fast book (`src/core`)

- **Price levels:** a flat array indexed by `price - minPrice`, one per side. Each level holds head, tail, total quantity and order count.
- **Orders:** a pre-allocated pool with a free list. Orders at a level form an intrusive doubly linked list using 32-bit pool indexes instead of pointers, which gives O(1) cancel.
- **Best price:** a hierarchical bitmap of non-empty levels, searched with `std::countr_zero` / `std::countl_zero`, so gaps between prices do not need a linear scan.
- **Order lookup:** an open-addressing hash map from order key to pool index, with fixed capacity set at startup. Deletion uses backward shifting instead of tombstones, so it does not degrade over a long run.
- **Pool full:** reject the order with a clear reason. Never allocate.

Document the memory cost of a wide price range and why a flat array is still the right choice here.

### 6.3 Core interface

```cpp
template <typename Sink>   // receives events; resolved at compile time, no virtual calls
class MatchingEngine {
public:
    explicit MatchingEngine(const EngineConfig& config, Sink& sink);
    void onCommand(const Command& command) noexcept;
};
```

The core never reads a clock. Any timestamp arrives inside the command, or replay would not be deterministic.

## 7. Protocol

Binary, little-endian, fixed-size messages. Decode with `std::memcpy` into structs; never `reinterpret_cast` a network buffer, which is undefined behaviour. Check every size and field offset with `static_assert`.

### Header, 8 bytes, on every message

| Offset | Field | Type |
| --- | --- | --- |
| 0 | length, including header | u16 |
| 2 | type | u8 |
| 3 | version | u8 |
| 4 | client sequence | u32 |

### NewOrder, 32 bytes

| Offset | Field | Type |
| --- | --- | --- |
| 8 | clientOrderId | u32 |
| 12 | symbolId | u32 |
| 16 | price (ignored for Market) | i64 |
| 24 | quantity | u32 |
| 28 | side | u8 |
| 29 | order type | u8 |
| 30 | time in force | u8 |
| 31 | flags (bit 0 = post-only) | u8 |

### CancelOrder, 16 bytes

| Offset | Field | Type |
| --- | --- | --- |
| 8 | clientOrderId | u32 |
| 12 | symbolId | u32 |

### ModifyOrder, 32 bytes

| Offset | Field | Type |
| --- | --- | --- |
| 8 | clientOrderId | u32 |
| 12 | symbolId | u32 |
| 16 | new price | i64 |
| 24 | new total quantity | u32 |
| 28 | padding, must be 0 | u32 |

### Login, 16 bytes

| Offset | Field | Type |
| --- | --- | --- |
| 8 | clientId | u32 |
| 12 | flags (bit 0 = send market data, others must be 0) | u32 |

### Outbound events

`LoginAccepted`, `Accepted`, `Rejected(reason)`, `Trade`, `Cancelled(reason)`, `Modified`, `TopOfBook`, `LevelUpdate`. Define the layouts in M4 and document them in `docs/PROTOCOL.md`.

- Every engine event carries the command sequence that caused it and its own increasing event sequence.
- Order for one new order: `Accepted`, then `Trade` events in match order, then `Cancelled` if a remainder is dropped. Rejected orders produce only `Rejected`.
- Each trade is reported to both sides, with the remaining quantity for the recipient's own order.
- TCP is a byte stream: handle partial messages and several messages in one read. Disconnect on a bad length, type or version.

## 8. Journal and replay

- Records hold a sequence number, client ID, the command and a CRC32C.
- Only inputs are journaled. Outputs are rebuilt by replaying.
- Two modes, chosen by config:
  - `async` (default): events go out immediately. The latest commands can be lost on power failure even though clients saw a response.
  - `sync`: the publisher holds an event until the journal's durable sequence reaches the command that caused it.
- Publish latency for both modes. The gap is the price of durability and a good interview topic.
- On startup, rebuild the books by replaying the journal. Truncate a torn final record. Corruption in the middle stops startup with an error.
- If a journal write or fsync fails, stop the engine.
- `tools/replay` prints a hash of all output events, and CI checks it does not change between builds and compilers.

## 9. Milestones

Each milestone ends with all tests passing in CI, docs updated, and a git tag.

### M0: Skeleton
- [ ] CMake presets, CI with GCC and Clang, sanitizer builds, formatter, clang-tidy

### M1: Reference book
- [ ] All rules in section 5 implemented in the simple version
- [ ] A named unit test for every rule and every rejection reason
- [ ] Invariant checker (10.1) runs after each command in tests

### M2: Fast book
- [ ] Pool, intrusive lists, bitmap, hash map, each with its own tests
- [ ] Differential test: 10 million seeded random commands give identical events from both books
- [ ] A test that counts allocations shows zero in `onCommand` after startup

### M3: Benchmarks and optimisation
- [ ] Reproducible order-flow generator and benchmark suite
- [ ] Reference vs fast comparison on the same recorded flow
- [ ] At least three optimisation attempts logged with `perf` evidence, including any that failed
- **The core is now a complete, demoable project. Tag `v0.1`.**

### M4: Runtime
- [ ] SPSC ring with acquire/release ordering, cached indexes and cache-line separation; clean under ThreadSanitizer
- [ ] Gateway, matching, publisher threads working over TCP
- [ ] Slow and malicious clients cannot stall the engine

### M5: Journal and replay
- [ ] Both durability modes, recovery, replay tool, determinism check in CI
- [ ] Crash test: kill the process at random points under load, restart, and check that the rebuilt book equals a replay through the reference book
- [ ] The README says that killing a process does not simulate power loss

### M6: Polish
- [ ] End-to-end latency results, README, diagram, recorded demo with a simple terminal book view
- [ ] A write-up of one optimisation: hypothesis, measurement, result
- [ ] Tag `v1.0`

### Stretch, only after v1.0
Self-trade prevention, cancel-on-disconnect, UDP multicast market data with gap recovery, sharding symbols across matching threads, rebuilding a book from public NASDAQ ITCH data. ITCH describes the results of matching, so it tests book building and not matching.

## 10. Testing

### 10.1 Invariants after every command
1. The book is never crossed: best bid is below best ask.
2. Each level's total quantity and count equal the sum over its orders.
3. No order in the book has zero remaining quantity.
4. Hash map size equals the number of resting orders, and pool used + free equals capacity.
5. The bitmap marks exactly the non-empty levels.
6. For every order: total = filled + cancelled + remaining, allowing for modifies.
7. No trade is worse than either order's limit price.

Run the full check on small books and sample it on large ones, since it is slow.

### 10.2 Methods
- **Differential testing:** same commands to both books, compare every event. On failure, shrink to a minimal command list and save it.
- **Fuzzing:** one libFuzzer target for the decoder and one for command sequences.
- **Sanitizers:** address and undefined behaviour on everything, thread on the runtime.
- Tests must cover: FOK exactly at available quantity and one above it, prices at both ends of the range, an empty book, pool exhaustion, modify racing a fill, reuse of a finished order's ID.

## 11. Benchmarks

Record in `docs/BENCHMARKS.md`: CPU, core pinning, frequency governor, compiler and flags, OS, commit hash and exact command.

**Order flow:** seeded generator with prices clustered around a moving mid. Default mix is 45% passive adds, 45% cancels, 10% orders that cross. Also run a deep book, a sparse book with wide gaps, and a burst that sweeps many levels.

**Measure:**
1. Core only: throughput and per-command latency by command type.
2. Wire to wire over loopback, at several fixed arrival rates, in both journal modes.

**Method:**
- Report p50, p99, p99.9 and max. Never averages alone.
- Generate inputs before timing starts, and warm up first.
- Timing a single operation costs time itself. Measure that overhead and report it.
- Measure from the **intended** send time at a fixed arrival rate, so stalls are not hidden (coordinated omission).
- State clearly that loopback has no real network latency.

**Starting targets.** These are guesses to aim at; replace them with measurements.

| Measure | Target |
| --- | --- |
| Core throughput, one thread, default mix | at least 5 million commands/s |
| Core latency, p99 | under 1 microsecond |
| Heap allocations on the matching thread after startup | 0 |
| Differences from the reference book | 0 |

## 12. Definition of done

- [ ] A stranger can clone, build and run the engine and load generator with a few documented commands
- [ ] README has: what it is, a diagram, a short demo, latency tables with method, and known limits
- [ ] CI covers both compilers, sanitizers, differential tests, short fuzz runs and the replay hash
- [ ] The owner can explain without notes: the book's data structures and their complexity, cache effects, acquire/release in the ring, why matching is single-threaded, sync vs async durability, and one failed optimisation

### Resume bullets to earn
Fill in X, Y and Z from real measurements only.

- Built a C++20 limit order book and matching engine processing X million orders/s on one core at Y ns p99, with zero heap allocation on the hot path.
- Improved throughput Xx over a `std::map` baseline using flat price levels, intrusive lists and a hierarchical bitmap, guided by hardware profiling.
- Verified correctness by differential testing against a reference model over X million randomised commands, with deterministic journal replay.

## 13. References

- *C++ Concurrency in Action* by Anthony Williams, chapters on the memory model and lock-free structures
- *What Every Programmer Should Know About Memory* by Ulrich Drepper
- LMAX Disruptor technical paper, for ring buffers and single-writer design
- NASDAQ's public ITCH and OUCH specifications, for realistic message design

## 14. First prompt for Claude Code

> Read MATCHING_ENGINE_SPEC.md fully. List anything ambiguous or wrong. Then propose a design for M0 only, and wait for my go-ahead before writing code.

## 15. Changes and clarifications made while building

The reasons are in `docs/DECISIONS.md`, by the number in brackets.

- **Login:** the padding at offset 12 became flags; bit 0 subscribes to market data. A subscriber first gets a snapshot of the book. [10]
- **Rings:** two more SPSC rings carry session messages between gateway and publisher. [9]
- **Invalid field values** (side, type and so on) are rejected by the engine. Only bad framing disconnects. [1]
- **Pool full:** every GTC order is rejected, even one that would trade at once. [4]
- **Modify to quantity 0** is rejected. [5]
- **Post-only** stays with an order through modifies. Order ids are unique per client across symbols. An unfillable FOK gives `Accepted`, then `Cancelled`. [6]
- **Market data** is interleaved with order events: a `LevelUpdate` follows the last trade at its level. [3]
- **Torn tail:** may span more than one record, as long as no intact record follows. [11]
- **Milestones** were built in one run at the owner's request, not with a stop after each (section 2, rules 1 and 2).
