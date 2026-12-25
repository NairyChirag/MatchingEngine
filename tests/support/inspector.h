// Checks the invariants of spec section 10.1 on an engine's internals.
// Each check returns an empty string, or a description of the first violation.
#pragma once

#include <set>
#include <string>
#include <vector>

#include "core/matching_engine.h"
#include "ref/reference_engine.h"

namespace me {

struct EngineInspector {
    template <typename Sink> static std::string check(const MatchingEngine<Sink>& engine) {
        std::uint64_t resting = 0;
        for (std::size_t b = 0; b < engine.books_.size(); ++b) {
            const OrderBook& book = engine.books_[b];
            const std::uint32_t bid = book.template best<Side::Buy>();
            const std::uint32_t ask = book.template best<Side::Sell>();
            if (bid != OrderBook::npos && ask != OrderBook::npos && bid >= ask)
                return "book is crossed";
            for (const Side side : {Side::Buy, Side::Sell}) {
                const std::uint32_t levels = book.indexOf(book.config().maxPrice) + 1;
                std::vector<std::uint32_t> occupied;
                for (std::uint32_t i = 0; i < levels; ++i) {
                    const Level& level = book.level(side, i);
                    LevelQuantity quantity = 0;
                    std::uint32_t count = 0;
                    OrderIndex prev = kNullOrder;
                    for (OrderIndex o = level.head; o != kNullOrder; o = engine.pool_[o].next) {
                        const Order& order = engine.pool_[o];
                        if (order.remaining == 0) return "resting order with nothing remaining";
                        if (order.prev != prev) return "broken prev link";
                        if (order.price != book.priceOf(i) || order.side != side ||
                            order.bookIndex != b)
                            return "order on the wrong level";
                        if (engine.orders_.find(order.key) != o) return "map does not find order";
                        quantity += order.remaining;
                        prev = o;
                        if (++count > engine.pool_.capacity()) return "cycle in level list";
                    }
                    if (level.tail != prev) return "tail is not the last order";
                    if (level.quantity != quantity) return "level quantity is not the sum";
                    if (level.count != count) return "level count is wrong";
                    if (book.occupied(side, i) != (count > 0)) return "bitmap disagrees with level";
                    if (count > 0) occupied.push_back(i);
                    resting += count;
                }
                if (const std::string e = checkNavigation(book, side, occupied); !e.empty())
                    return e;
            }
        }
        if (engine.orders_.size() != resting) return "map size is not the resting count";
        std::uint64_t freeSlots = 0;
        for (OrderIndex o = engine.pool_.freeHead(); o != kNullOrder; o = engine.pool_[o].next)
            if (++freeSlots > engine.pool_.capacity()) return "cycle in free list";
        if (freeSlots != engine.pool_.freeCount()) return "free count is wrong";
        if (freeSlots + resting != engine.pool_.capacity()) return "pool slot leaked";
        return {};
    }

    template <typename Sink> static std::string check(const ref::ReferenceEngine<Sink>& engine) {
        std::size_t resting = 0;
        for (const auto& [id, book] : engine.books_) {
            if (!book.bids.empty() && !book.asks.empty() &&
                book.bids.rbegin()->first >= book.asks.begin()->first)
                return "book is crossed";
            for (const auto* side : {&book.bids, &book.asks})
                for (const auto& [price, level] : *side) {
                    const auto& queue = level.queue;
                    LevelQuantity quantity = 0;
                    if (queue.empty()) return "empty level left behind";
                    for (auto it = queue.begin(); it != queue.end(); ++it) {
                        if (it->remaining() == 0) return "resting order with nothing remaining";
                        if (it->price != price || it->symbolId != id)
                            return "order on the wrong level";
                        const auto live =
                            engine.live_.find(makeKey(it->clientId, it->clientOrderId));
                        if (live == engine.live_.end() || &*live->second != &*it)
                            return "map does not find order";
                        quantity += it->remaining();
                        ++resting;
                    }
                    if (quantity != level.quantity) return "level quantity is not the sum";
                }
        }
        if (resting != engine.live_.size()) return "map size is not the resting count";
        if (resting > engine.capacity_) return "over capacity";
        return {};
    }

private:
    // Walks best to worst through the bitmap's upper layers.
    static std::string checkNavigation(const OrderBook& book, Side side,
                                       const std::vector<std::uint32_t>& ascending) {
        std::vector<std::uint32_t> walked;
        if (side == Side::Sell) {
            for (auto i = book.best<Side::Sell>(); i != OrderBook::npos;
                 i = book.worse<Side::Sell>(i))
                walked.push_back(i);
        } else {
            for (auto i = book.best<Side::Buy>(); i != OrderBook::npos;
                 i = book.worse<Side::Buy>(i))
                walked.insert(walked.begin(), i);
        }
        return walked == ascending ? "" : "bitmap navigation is wrong";
    }
};

} // namespace me
