// Open-addressing map from order key to pool index, with linear probing.
// The table is at least twice the order capacity, so it never fills and never
// rehashes. Erase shifts later entries back instead of leaving tombstones, so
// probe lengths depend on what is in the map now and not on its history.
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>

#include "core/huge_page_allocator.h"
#include "core/order_pool.h"
#include "core/types.h"

namespace me {

class OrderMap {
public:
    OrderMap(std::uint32_t maxEntries, std::uint64_t seed)
        : slots_(std::bit_ceil(static_cast<std::size_t>(maxEntries) * 2)), mask_(slots_.size() - 1),
          seed_(seed) {}

    [[nodiscard]] OrderIndex find(OrderKey key) const noexcept {
        for (std::size_t i = home(key);; i = (i + 1) & mask_) {
            const Slot& s = slots_[i];
            if (s.value == kNullOrder) return kNullOrder;
            if (s.key == key) return s.value;
        }
    }

    // The key must not be present.
    void insert(OrderKey key, OrderIndex value) noexcept {
        std::size_t i = home(key);
        while (slots_[i].value != kNullOrder) i = (i + 1) & mask_;
        slots_[i] = Slot{key, value, 0};
        ++size_;
    }

    bool erase(OrderKey key) noexcept {
        std::size_t hole = home(key);
        for (;; hole = (hole + 1) & mask_) {
            if (slots_[hole].value == kNullOrder) return false;
            if (slots_[hole].key == key) break;
        }
        for (std::size_t i = (hole + 1) & mask_; slots_[i].value != kNullOrder;
             i = (i + 1) & mask_) {
            // An entry may fill the hole only if the hole is not before its
            // home, or a later find would stop short of it. Distances are taken
            // modulo the table size so wrap-around needs no special case.
            const std::size_t fromHome = (i - home(slots_[i].key)) & mask_;
            const std::size_t fromHole = (i - hole) & mask_;
            if (fromHome >= fromHole) {
                slots_[hole] = slots_[i];
                hole = i;
            }
        }
        slots_[hole].value = kNullOrder;
        --size_;
        return true;
    }

    [[nodiscard]] std::uint32_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t slotCount() const noexcept { return slots_.size(); }

private:
    struct Slot {
        OrderKey key = 0;
        OrderIndex value = kNullOrder; // kNullOrder marks an empty slot; every key is legal
        std::uint32_t reserved = 0;
    };

    [[nodiscard]] std::size_t home(OrderKey key) const noexcept {
        // MurmurHash3's finaliser. Clients choose half of the key, so a plain
        // multiply would let one build long probe chains on purpose.
        std::uint64_t h = key ^ seed_;
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdULL;
        h ^= h >> 33;
        h *= 0xc4ceb9fe1a85ec53ULL;
        h ^= h >> 33;
        return static_cast<std::size_t>(h) & mask_;
    }

    HugeVector<Slot> slots_;
    std::size_t mask_;
    std::uint64_t seed_;
    std::uint32_t size_ = 0;
};

} // namespace me
