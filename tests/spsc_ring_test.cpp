#include <gtest/gtest.h>

#include <thread>

#include "core/types.h"
#include "runtime/spsc_ring.h"

namespace me {
namespace {

TEST(SpscRing, FillsAndDrainsInOrder) {
    SpscRing<int> ring(4);
    EXPECT_EQ(ring.capacity(), 4U);
    EXPECT_EQ(ring.readable(), 0U);
    for (int round = 0; round < 10; ++round) {
        for (int i = 0; i < 4; ++i) EXPECT_TRUE(ring.tryPush(i));
        EXPECT_FALSE(ring.hasSpace());
        EXPECT_FALSE(ring.tryPush(99));
        int out = -1;
        for (int i = 0; i < 4; ++i) {
            ASSERT_TRUE(ring.tryPop(out));
            EXPECT_EQ(out, i);
        }
        EXPECT_FALSE(ring.tryPop(out));
    }
}

TEST(SpscRing, BatchesArePeekedThenConsumed) {
    SpscRing<int> ring(8);
    for (int i = 0; i < 5; ++i) ASSERT_TRUE(ring.tryPush(i));
    ASSERT_EQ(ring.readable(), 5U);
    EXPECT_EQ(ring.peek(3), 3);
    ring.consume(4);
    EXPECT_EQ(ring.readable(), 1U);
    EXPECT_EQ(ring.peek(), 4);
}

TEST(SpscRing, IndexesDoNotShareACacheLine) { EXPECT_GE(sizeof(SpscRing<int>), 3 * kCacheLine); }

// Each item is wider than a word, so a missing release or acquire shows up as a
// torn item here and as a data race under ThreadSanitizer.
TEST(SpscRing, TwoThreadsSeeEveryItemWholeAndInOrder) {
    constexpr std::uint64_t kItems = 2'000'000;
    SpscRing<Command> ring(64);
    std::thread producer([&] {
        Command c;
        for (std::uint64_t i = 1; i <= kItems; ++i) {
            c.sequence = i;
            c.timestampNs = i * 3;
            c.price = -static_cast<Price>(i);
            c.quantity = static_cast<Quantity>(i);
            while (!ring.tryPush(c)) std::this_thread::yield();
        }
    });
    std::uint64_t wrong = 0;
    for (std::uint64_t expected = 1; expected <= kItems;) {
        const std::size_t n = ring.readable();
        if (n == 0) std::this_thread::yield();
        for (std::size_t i = 0; i < n; ++i, ++expected) {
            const Command& c = ring.peek(i);
            wrong += c.sequence != expected || c.timestampNs != expected * 3 ||
                     c.price != -static_cast<Price>(expected) ||
                     c.quantity != static_cast<Quantity>(expected);
        }
        ring.consume(n);
    }
    producer.join();
    EXPECT_EQ(wrong, 0U);
}

} // namespace
} // namespace me
