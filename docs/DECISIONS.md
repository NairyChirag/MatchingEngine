# Decisions

Each entry: context, options, choice, consequence. Entries marked **spec** settle something the spec left open or changed; section 15 of the spec lists them too.

## 1. Commands carry raw enum bytes (**spec**)
- **Context:** a client can send side = 7. Who refuses it?
- **Options:** disconnect in the gateway; reject in the engine.
- **Choice:** the gateway judges framing only (length, type, version, padding). Field values go to the engine, which sends a sequenced `Rejected`.
- **Consequence:** a bad value costs the client one order and not its connection, and rejections replay like everything else.

## 2. One 64-byte `Event` with a union (**spec**)
- **Options:** `std::variant`; one ring per type; a flat struct; a tagged union.
- **Choice:** a tagged union, exactly one cache line, with every byte written.
- **Consequence:** events can be compared with `memcmp` and hashed as bytes, which the differential test and the replay hash depend on. `static_assert`s forbid hidden padding.

## 3. Market data is interleaved with order events (**spec**)
- **Context:** the spec fixes the order `Accepted`, `Trade`s, `Cancelled`, but not where `LevelUpdate` goes.
- **Options:** collect touched levels and send them at the end; send each when the level is finished.
- **Choice:** right after the last trade at that level. `TopOfBook` comes last, at most once per command.
- **Consequence:** no scratch buffer, whose worst case is every level in the book. Order events keep the promised order among themselves.

## 4. A full pool rejects every GTC order, even one that would trade (**spec**)
- **Context:** a rejected order must produce only `Rejected`, but whether a remainder needs a slot is known only after matching.
- **Options:** simulate the match first; cancel the remainder with a new reason; check up front.
- **Choice:** check up front. IOC, FOK and market orders never need a slot and still trade.
- **Consequence:** simple and predictable. A GTC order that would have filled completely is refused in this rare state.

## 5. Modify to quantity 0 is rejected (**spec**)
- **Context:** 5.1 says quantities are above 0; 5.4 says a total at or below the filled quantity cancels.
- **Choice:** `InvalidQuantity`. Cancelling has its own message.

## 6. Modify details (**spec**)
- Post-only stays with the order for its whole life.
- An order id is unique per client across all symbols, and a cancel or modify that names the wrong symbol gets `UnknownOrder`.
- An unfillable FOK gives `Accepted` then `Cancelled`, because the spec calls it cancelled and not rejected.

## 7. Backward-shift deletion and a seeded hash
- **Context:** clients choose half of every key. Tombstones make a long-running table slower and slower.
- **Slots:** 8 bytes, a 32-bit hash tag and the pool index. A tag match is confirmed against the key in the order.
- **Choice:** linear probing at most half full, backward-shift erase, MurmurHash3 finaliser over `key ^ seed`. The server picks a random seed at startup.
- **Consequence:** probe length depends only on the current contents, and a client cannot aim for collisions. The seed changes memory layout and never output, so replay is unaffected (tested).

## 8. A flat array of levels
- **Cost:** 24 bytes per level per side. 100,000 ticks cost 4.8 MB per symbol; the 2^26 tick maximum costs 3.2 GB.
- **Why it is right here:** price to level is one subtraction, no pointer is followed, and activity clusters near the touch, so only a few cache lines are hot however large the array is. The bitmap makes gaps cheap. A tree needs a cache miss per step.
- **When it is wrong:** instruments with a huge range at a tiny tick. Those need a sliding window or a sparse structure.

## 9. Session messages use two extra rings (**spec**)
- **Context:** the diagram shows no path for "client 5 logged in on this socket" or "I am done with this socket".
- **Choice:** gateway to publisher (`control`) and publisher to gateway (`released`), both SPSC.
- **Consequence:** the publisher is the only thread that writes to sockets and the gateway the only one that closes them. A descriptor is closed only after the publisher has said it is finished, so a reused number can never receive another client's messages. The publisher reads events first and control second: the acquire on the event ring then guarantees that the login which led to an event is visible.

## 10. Login carries a market data flag (**spec**)
- **Context:** the spec publishes market data but does not say to whom.
- **Options:** everyone; a subscribe message; a login flag.
- **Choice:** the four bytes the spec called padding are now flags, bit 0 = market data. Zero keeps the old meaning.
- **Consequence:** order-entry clients are not flooded. The publisher keeps its own copy of the levels and sends it to a new subscriber, or a late joiner could never build a correct book.

## 11. Journal tail: cut off damage only if nothing intact follows (**spec**)
- **Context:** the spec truncates "a torn final record", but records are written in batches, so a power cut can damage several.
- **Choice:** damage followed by any intact record is corruption and stops startup. Damage up to the end of the file is a torn tail and is cut off, however long, and the size is printed.
- **Consequence:** a drive that writes a batch out of order can leave an intact record after a damaged one. The engine then refuses to start instead of guessing. That is the safe direction, and a person has to decide.

## 12. No retry after a failed fsync
- **Context:** on Linux a failed `fsync` may mark the dirty pages clean, so a second call can succeed for data that was never written.
- **Choice:** the first failure stops the engine.

## 13. Async mode syncs every 10 ms, sync mode after every batch
- **Choice:** both modes run the same journal loop. In sync mode, commands that arrive during an `fdatasync` form the next batch (group commit), so the cost per command falls as load rises.
- **Consequence:** the modes differ in when the publisher may speak and in how often the disk is asked.

## 14. The config is stored in the journal
- **Context:** the same commands give other output under another price range or capacity.
- **Choice:** the header holds the config, and startup refuses a mismatch. The replay tool needs only the file.

## 15. Header-only core
- **Context:** the engine is a template over its sink so that `onEvent` can be inlined.
- **Consequence:** the core cannot live in a `.cpp`. Compile times are fine at this size.

## 16. Performance choices
Huge pages, 32-byte orders, 8-byte hash slots, a cached best price and prefetching were each kept or rejected on measurements. See the optimisation log in [BENCHMARKS.md](BENCHMARKS.md).
- **Consequence of the cached best price:** it duplicates what the bitmap knows. The invariant check walks each book from the cached value and compares the result with a scan of every level.
- **Consequence of 32-byte orders:** at most 65,536 symbols, checked at startup.
