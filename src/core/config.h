#pragma once

#include <cstdint>
#include <stdexcept>
#include <vector>

#include "core/types.h"

namespace me {

struct SymbolConfig {
    std::uint32_t id = 0;
    Price minPrice = 0;
    Price maxPrice = 0; // inclusive
    friend bool operator==(const SymbolConfig&, const SymbolConfig&) = default;
};

struct EngineConfig {
    std::vector<SymbolConfig> symbols;
    std::uint32_t orderCapacity = 1U << 20; // resting orders across all symbols
    // Perturbs the order map's hash so clients cannot aim for collisions. It
    // changes memory layout only, never output, so it is not journaled.
    std::uint64_t hashSeed = 0;
};

inline constexpr std::uint64_t kMaxLevelsPerSymbol = 1ULL << 26;
inline constexpr std::uint32_t kMaxOrderCapacity = 1U << 28;
inline constexpr std::size_t kMaxSymbols = 1U << 16; // Order::bookIndex is 16 bits

// Runs once at startup, where throwing is fine.
inline void validateConfig(const EngineConfig& config) {
    if (config.symbols.empty()) throw std::invalid_argument("no symbols configured");
    if (config.symbols.size() > kMaxSymbols) throw std::invalid_argument("too many symbols");
    if (config.orderCapacity == 0 || config.orderCapacity > kMaxOrderCapacity)
        throw std::invalid_argument("order capacity out of range");
    for (std::size_t i = 0; i < config.symbols.size(); ++i) {
        const SymbolConfig& s = config.symbols[i];
        if (s.minPrice > s.maxPrice) throw std::invalid_argument("minPrice above maxPrice");
        // Unsigned subtraction: the signed difference could overflow.
        const std::uint64_t span =
            static_cast<std::uint64_t>(s.maxPrice) - static_cast<std::uint64_t>(s.minPrice);
        if (span >= kMaxLevelsPerSymbol) throw std::invalid_argument("price range too wide");
        for (std::size_t j = 0; j < i; ++j)
            if (config.symbols[j].id == s.id) throw std::invalid_argument("duplicate symbol id");
    }
}

} // namespace me
