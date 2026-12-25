// Order-sensitive hashes for comparing runs: of an event stream, and of a book.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "core/types.h"

namespace me {

class Hash {
public:
    // FNV-1a over 64-bit words, with an extra shift so high bits reach low ones.
    void add(std::uint64_t word) noexcept {
        state_ = (state_ ^ word) * 0x100000001b3ULL;
        state_ ^= state_ >> 29;
    }
    void add(const Event& e) noexcept {
        std::uint64_t words[sizeof(Event) / 8];
        __builtin_memcpy(words, &e, sizeof e);
        for (const std::uint64_t w : words) add(w);
    }
    [[nodiscard]] std::uint64_t value() const noexcept { return state_; }

private:
    std::uint64_t state_ = 0xcbf29ce484222325ULL;
};

struct HashSink {
    Hash hash;
    std::uint64_t events = 0;
    void onEvent(const Event& e) noexcept {
        hash.add(e);
        ++events;
    }
};

// Covers every resting order, its fills and its place in the queue.
template <typename Engine> std::uint64_t hashBook(const Engine& engine) {
    Hash hash;
    engine.forEachOrder([&](std::uint32_t symbol, Side side, Price price, std::uint32_t client,
                            std::uint32_t id, Quantity remaining, Quantity filled) {
        hash.add((static_cast<std::uint64_t>(symbol) << 1) | static_cast<std::uint64_t>(side));
        hash.add(static_cast<std::uint64_t>(price));
        hash.add(makeKey(client, id));
        hash.add((static_cast<std::uint64_t>(remaining) << 32) | filled);
    });
    return hash.value();
}

} // namespace me
