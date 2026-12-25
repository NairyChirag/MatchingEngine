// CRC-32C (Castagnoli), one byte at a time from a table built at compile time.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace me {

namespace detail {
constexpr std::array<std::uint32_t, 256> makeCrc32cTable() {
    std::array<std::uint32_t, 256> table{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int bit = 0; bit < 8; ++bit) c = (c >> 1) ^ ((c & 1) != 0 ? 0x82F63B78U : 0U);
        table[i] = c;
    }
    return table;
}
inline constexpr auto kCrc32cTable = makeCrc32cTable();
} // namespace detail

inline std::uint32_t crc32c(std::span<const std::byte> bytes) noexcept {
    std::uint32_t c = ~0U;
    for (const std::byte b : bytes)
        c = (c >> 8) ^ detail::kCrc32cTable[(c ^ static_cast<std::uint32_t>(b)) & 0xFF];
    return ~c;
}

} // namespace me
