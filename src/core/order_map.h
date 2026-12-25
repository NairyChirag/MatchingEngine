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

    // keyOf(index) must return the key stored under that index. Slots hold only
    // part of the hash, so a match is confirmed against the order itself, which
    // the caller is about to read anyway.
    template <typename KeyOf>
    [[nodiscard]] OrderIndex find(OrderKey key, KeyOf&& keyOf) const noexcept {
        const std::uint32_t tag = hash(key);
        for (std::size_t i = tag & mask_;; i = (i + 1) & mask_) {
            const Slot& s = slots_[i];
            if (s.value == kNullOrder) return kNullOrder;
            if (s.tag == tag && keyOf(s.value) == key) return s.value;
        }
    }

    // Hints for a lookup that is coming soon; neither changes anything.
    void prefetchSlot(OrderKey key) const noexcept {
        __builtin_prefetch(&slots_[hash(key) & mask_]);
    }
    // Where the order probably is: the first slot whose tag matches.
    [[nodiscard]] OrderIndex guess(OrderKey key) const noexcept {
        const std::uint32_t tag = hash(key);
        const Slot& s = slots_[tag & mask_];
        return s.tag == tag ? s.value : kNullOrder;
    }

    // The key must not be present.
    void insert(OrderKey key, OrderIndex value) noexcept {
        const std::uint32_t tag = hash(key);
        std::size_t i = tag & mask_;
        while (slots_[i].value != kNullOrder) i = (i + 1) & mask_;
        slots_[i] = Slot{tag, value};
        ++size_;
    }

    // The key must be present, stored under `value`. Every value is stored once,
    // so it identifies the slot without looking at any key.
    void erase(OrderKey key, OrderIndex value) noexcept {
        std::size_t hole = hash(key) & mask_;
        while (slots_[hole].value != value) hole = (hole + 1) & mask_;
        for (std::size_t i = (hole + 1) & mask_; slots_[i].value != kNullOrder;
             i = (i + 1) & mask_) {
            // An entry may fill the hole only if the hole is not before its
            // home, or a later find would stop short of it. Distances are taken
            // modulo the table size so wrap-around needs no special case.
            const std::size_t fromHome = (i - slots_[i].tag) & mask_;
            const std::size_t fromHole = (i - hole) & mask_;
            if (fromHome >= fromHole) {
                slots_[hole] = slots_[i];
                hole = i;
            }
        }
        slots_[hole].value = kNullOrder;
        --size_;
    }

    [[nodiscard]] std::uint32_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t slotCount() const noexcept { return slots_.size(); }

private:
    // Eight slots to a cache line.
    struct Slot {
        std::uint32_t tag = 0;         // the hash; its low bits are the home slot
        OrderIndex value = kNullOrder; // kNullOrder marks an empty slot
    };
    static_assert(sizeof(Slot) == 8);

    [[nodiscard]] std::uint32_t hash(OrderKey key) const noexcept {
        // MurmurHash3's finaliser. Clients choose half of the key, so a plain
        // multiply would let one build long probe chains on purpose.
        std::uint64_t h = key ^ seed_;
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdULL;
        h ^= h >> 33;
        h *= 0xc4ceb9fe1a85ec53ULL;
        h ^= h >> 33;
        return static_cast<std::uint32_t>(h);
    }

    HugeVector<Slot> slots_;
    std::size_t mask_;
    std::uint64_t seed_;
    std::uint32_t size_ = 0;
};

} // namespace me
