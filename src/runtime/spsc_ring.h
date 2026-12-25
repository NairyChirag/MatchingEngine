// Bounded lock-free queue for exactly one producer and one consumer thread.
#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

namespace me {

// Fixed rather than std::hardware_destructive_interference_size, whose value
// GCC warns may change with compiler flags.
inline constexpr std::size_t kCacheLine = 64;

template <typename T> class SpscRing {
    static_assert(std::is_trivially_copyable_v<T>);

public:
    explicit SpscRing(std::size_t minCapacity)
        : slots_(std::bit_ceil(minCapacity)), mask_(slots_.size() - 1) {}

    SpscRing(const SpscRing&) = delete;
    SpscRing& operator=(const SpscRing&) = delete;

    [[nodiscard]] std::size_t capacity() const noexcept { return slots_.size(); }

    // --- producer thread only ---

    [[nodiscard]] bool hasSpace() noexcept {
        const std::uint64_t tail = producer_.tail.load(std::memory_order_relaxed); // own variable
        if (tail - producer_.cachedHead < slots_.size()) return true;
        // Looks full. Only now touch the consumer's cache line. Acquire pairs
        // with the release in consume(): the consumer has finished reading any
        // slot we are about to overwrite.
        producer_.cachedHead = consumer_.head.load(std::memory_order_acquire);
        return tail - producer_.cachedHead < slots_.size();
    }

    [[nodiscard]] bool tryPush(const T& value) noexcept {
        if (!hasSpace()) return false;
        const std::uint64_t tail = producer_.tail.load(std::memory_order_relaxed);
        slots_[tail & mask_] = value;
        // Release: whoever sees the new tail also sees the slot's contents, and
        // everything else this thread wrote before now.
        producer_.tail.store(tail + 1, std::memory_order_release);
        return true;
    }

    // --- consumer thread only ---

    // Items ready to read. Uses the cached tail until it runs out.
    [[nodiscard]] std::size_t readable() noexcept {
        const std::uint64_t head = consumer_.head.load(std::memory_order_relaxed); // own variable
        if (consumer_.cachedTail == head)
            consumer_.cachedTail = producer_.tail.load(std::memory_order_acquire);
        return static_cast<std::size_t>(consumer_.cachedTail - head);
    }

    // Item `offset` places from the front; offset must be below readable().
    [[nodiscard]] const T& peek(std::size_t offset = 0) const noexcept {
        return slots_[(consumer_.head.load(std::memory_order_relaxed) + offset) & mask_];
    }

    void consume(std::size_t count) noexcept {
        consumer_.head.store(consumer_.head.load(std::memory_order_relaxed) + count,
                             std::memory_order_release);
    }

    [[nodiscard]] bool tryPop(T& out) noexcept {
        if (readable() == 0) return false;
        out = peek();
        consume(1);
        return true;
    }

private:
    // Each side's index sits with that side's private copy of the other index,
    // on its own cache line. Sharing a line would bounce it between cores on
    // every operation (false sharing). Indexes only grow; 64 bits never wrap.
    struct alignas(kCacheLine) Producer {
        std::atomic<std::uint64_t> tail{0};
        std::uint64_t cachedHead = 0;
    };
    struct alignas(kCacheLine) Consumer {
        std::atomic<std::uint64_t> head{0};
        std::uint64_t cachedTail = 0;
    };

    std::vector<T> slots_;
    std::size_t mask_;
    Producer producer_;
    Consumer consumer_;
};

} // namespace me
