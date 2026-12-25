// Set of small integers as a tree of 64-bit words. A bit in layer n+1 says
// whether the matching word in layer n is non-zero, so finding the first, last,
// next or previous member reads a few words however wide the gaps are.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace me {

class HierarchicalBitmap {
public:
    static constexpr std::uint32_t npos = UINT32_MAX;

    explicit HierarchicalBitmap(std::uint32_t size) {
        std::size_t total = 0;
        std::uint32_t bits = size == 0 ? 1 : size;
        do {
            const std::uint32_t words = (bits + 63) / 64;
            offset_[depth_++] = total;
            total += words;
            bits = words;
        } while (bits > 1);
        words_.assign(total, 0);
    }

    void set(std::uint32_t i) noexcept {
        for (std::uint32_t layer = 0; layer < depth_; ++layer) {
            std::uint64_t& w = word(layer, i >> 6);
            const bool wasEmpty = w == 0;
            w |= 1ULL << (i & 63);
            if (!wasEmpty) return; // the layers above already know
            i >>= 6;
        }
    }

    void clear(std::uint32_t i) noexcept {
        for (std::uint32_t layer = 0; layer < depth_; ++layer) {
            std::uint64_t& w = word(layer, i >> 6);
            w &= ~(1ULL << (i & 63));
            if (w != 0) return;
            i >>= 6;
        }
    }

    [[nodiscard]] bool test(std::uint32_t i) const noexcept {
        return ((word(0, i >> 6) >> (i & 63)) & 1) != 0;
    }

    [[nodiscard]] std::uint32_t first() const noexcept {
        return word(depth_ - 1, 0) == 0 ? npos : descendFirst(depth_, 0);
    }
    [[nodiscard]] std::uint32_t last() const noexcept {
        return word(depth_ - 1, 0) == 0 ? npos : descendLast(depth_, 0);
    }

    // Smallest member above i, or npos.
    [[nodiscard]] std::uint32_t next(std::uint32_t i) const noexcept {
        for (std::uint32_t layer = 0; layer < depth_; ++layer) {
            const std::uint32_t bit = i & 63;
            const std::uint32_t index = i >> 6;
            // Shifting by 64 is undefined, so bit 63 needs its own case.
            const std::uint64_t above = bit == 63 ? 0 : word(layer, index) & (~0ULL << (bit + 1));
            if (above != 0)
                return descendFirst(layer, index * 64 +
                                               static_cast<std::uint32_t>(std::countr_zero(above)));
            i = index;
        }
        return npos;
    }

    // Largest member below i, or npos.
    [[nodiscard]] std::uint32_t prev(std::uint32_t i) const noexcept {
        for (std::uint32_t layer = 0; layer < depth_; ++layer) {
            const std::uint32_t index = i >> 6;
            const std::uint64_t below = word(layer, index) & ((1ULL << (i & 63)) - 1);
            if (below != 0)
                return descendLast(layer, index * 64 + 63 -
                                              static_cast<std::uint32_t>(std::countl_zero(below)));
            i = index;
        }
        return npos;
    }

private:
    // `index` names a word in `layer - 1`; walk down to a member.
    [[nodiscard]] std::uint32_t descendFirst(std::uint32_t layer,
                                             std::uint32_t index) const noexcept {
        while (layer-- > 0)
            index = index * 64 + static_cast<std::uint32_t>(std::countr_zero(word(layer, index)));
        return index;
    }
    [[nodiscard]] std::uint32_t descendLast(std::uint32_t layer,
                                            std::uint32_t index) const noexcept {
        while (layer-- > 0)
            index =
                index * 64 + 63 - static_cast<std::uint32_t>(std::countl_zero(word(layer, index)));
        return index;
    }

    std::uint64_t& word(std::uint32_t layer, std::uint32_t i) noexcept {
        return words_[offset_[layer] + i];
    }
    [[nodiscard]] const std::uint64_t& word(std::uint32_t layer, std::uint32_t i) const noexcept {
        return words_[offset_[layer] + i];
    }

    std::vector<std::uint64_t> words_;
    std::array<std::size_t, 6> offset_{}; // 64^6 exceeds 2^32
    std::uint32_t depth_ = 0;
};

} // namespace me
