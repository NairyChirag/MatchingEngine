// Fixed set of order slots with a free list threaded through `next`.
#pragma once

#include "core/huge_page_allocator.h"
#include <cstdint>

#include "core/types.h"

namespace me {

// Pool indexes instead of pointers: half the size, and valid wherever the pool
// is mapped.
using OrderIndex = std::uint32_t;
inline constexpr OrderIndex kNullOrder = UINT32_MAX;

// 32 bytes, so two orders share a cache line and none straddles two. The price
// is kept as a level index, which is half the size of a tick count.
struct Order {
    OrderKey key;
    Quantity remaining;
    Quantity filled; // total = filled + remaining
    OrderIndex next;
    OrderIndex prev;
    std::uint32_t level;
    std::uint16_t bookIndex;
    Side side;
    std::uint8_t flags;
};
static_assert(sizeof(Order) == 32);

class OrderPool {
public:
    explicit OrderPool(std::uint32_t capacity) : orders_(capacity), free_(capacity) {
        for (std::uint32_t i = 0; i < capacity; ++i)
            orders_[i].next = i + 1 < capacity ? i + 1 : kNullOrder;
        freeHead_ = capacity > 0 ? 0 : kNullOrder;
    }

    // Last in, first out, so a reused slot is likely still in cache.
    [[nodiscard]] OrderIndex allocate() noexcept {
        const OrderIndex index = freeHead_;
        if (index != kNullOrder) {
            freeHead_ = orders_[index].next;
            --free_;
        }
        return index;
    }

    void release(OrderIndex index) noexcept {
        orders_[index].next = freeHead_;
        freeHead_ = index;
        ++free_;
    }

    Order& operator[](OrderIndex index) noexcept { return orders_[index]; }
    const Order& operator[](OrderIndex index) const noexcept { return orders_[index]; }

    [[nodiscard]] std::uint32_t freeCount() const noexcept { return free_; }
    [[nodiscard]] std::uint32_t capacity() const noexcept {
        return static_cast<std::uint32_t>(orders_.size());
    }
    [[nodiscard]] OrderIndex freeHead() const noexcept { return freeHead_; }

private:
    HugeVector<Order> orders_;
    std::uint32_t free_;
    OrderIndex freeHead_ = kNullOrder;
};

} // namespace me
