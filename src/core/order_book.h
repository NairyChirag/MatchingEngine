// One symbol's resting orders. Knows about levels and queues, not about events
// or matching rules.
#pragma once

#include <cstdint>

#include "core/bitmap.h"
#include "core/config.h"
#include "core/huge_page_allocator.h"
#include "core/order_pool.h"
#include "core/types.h"

namespace me {

struct Level {
    LevelQuantity quantity = 0;
    OrderIndex head = kNullOrder; // oldest
    OrderIndex tail = kNullOrder; // newest
    std::uint32_t count = 0;
    std::uint32_t reserved = 0;
};

class OrderBook {
public:
    static constexpr std::uint32_t npos = HierarchicalBitmap::npos;

    explicit OrderBook(const SymbolConfig& config)
        : config_(config), sides_{BookSide(levelCount(config)), BookSide(levelCount(config))} {}

    [[nodiscard]] const SymbolConfig& config() const noexcept { return config_; }
    [[nodiscard]] bool inRange(Price p) const noexcept {
        return p >= config_.minPrice && p <= config_.maxPrice;
    }
    [[nodiscard]] std::uint32_t indexOf(Price p) const noexcept {
        return static_cast<std::uint32_t>(p - config_.minPrice);
    }
    [[nodiscard]] Price priceOf(std::uint32_t index) const noexcept {
        return config_.minPrice + static_cast<Price>(index);
    }

    [[nodiscard]] Level& level(Side side, std::uint32_t index) noexcept {
        return at(side).levels[index];
    }
    [[nodiscard]] const Level& level(Side side, std::uint32_t index) const noexcept {
        return at(side).levels[index];
    }

    // Highest bid or lowest ask, or npos.
    template <Side S> [[nodiscard]] std::uint32_t best() const noexcept { return at(S).best; }
    // Next occupied level away from the touch, or npos.
    template <Side S> [[nodiscard]] std::uint32_t worse(std::uint32_t index) const noexcept {
        if constexpr (S == Side::Buy)
            return at(S).occupied.prev(index);
        else
            return at(S).occupied.next(index);
    }
    [[nodiscard]] bool occupied(Side side, std::uint32_t index) const noexcept {
        return at(side).occupied.test(index);
    }

    void pushBack(OrderPool& pool, OrderIndex orderIndex) noexcept {
        Order& order = pool[orderIndex];
        BookSide& side = at(order.side);
        const std::uint32_t index = order.level;
        Level& lvl = side.levels[index];
        order.next = kNullOrder;
        order.prev = lvl.tail;
        if (lvl.tail == kNullOrder) {
            lvl.head = orderIndex;
            side.occupied.set(index);
            if (side.best == npos ||
                (order.side == Side::Buy ? index > side.best : index < side.best))
                side.best = index;
        } else {
            pool[lvl.tail].next = orderIndex;
        }
        lvl.tail = orderIndex;
        lvl.quantity += order.remaining;
        ++lvl.count;
    }

    // Unlinks the order and takes its remaining quantity off the level.
    void remove(OrderPool& pool, OrderIndex orderIndex) noexcept {
        const Order& order = pool[orderIndex];
        BookSide& side = at(order.side);
        const std::uint32_t index = order.level;
        Level& lvl = side.levels[index];
        if (order.prev == kNullOrder)
            lvl.head = order.next;
        else
            pool[order.prev].next = order.next;
        if (order.next == kNullOrder)
            lvl.tail = order.prev;
        else
            pool[order.next].prev = order.prev;
        lvl.quantity -= order.remaining;
        if (--lvl.count == 0) {
            side.occupied.clear(index);
            if (index == side.best)
                side.best = order.side == Side::Buy ? side.occupied.last() : side.occupied.first();
        }
    }

    TopInfo lastTop{}; // what the last TopOfBook event said

private:
    struct BookSide {
        explicit BookSide(std::uint32_t count) : levels(count), occupied(count) {}
        HugeVector<Level> levels;
        HierarchicalBitmap occupied;
        std::uint32_t best = npos;
    };

    static std::uint32_t levelCount(const SymbolConfig& c) {
        return static_cast<std::uint32_t>(c.maxPrice - c.minPrice + 1);
    }
    BookSide& at(Side side) noexcept { return sides_[static_cast<std::size_t>(side)]; }
    [[nodiscard]] const BookSide& at(Side side) const noexcept {
        return sides_[static_cast<std::size_t>(side)];
    }

    SymbolConfig config_;
    BookSide sides_[2];
};

} // namespace me
