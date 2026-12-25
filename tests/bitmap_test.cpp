#include <gtest/gtest.h>

#include <set>

#include "core/bitmap.h"
#include "core/random.h"

namespace me {
namespace {

constexpr auto npos = HierarchicalBitmap::npos;

TEST(Bitmap, EmptyHasNoMembers) {
    const HierarchicalBitmap b(1000);
    EXPECT_EQ(b.first(), npos);
    EXPECT_EQ(b.last(), npos);
    EXPECT_EQ(b.next(0), npos);
    EXPECT_EQ(b.prev(999), npos);
}

TEST(Bitmap, SingleBitUniverse) {
    HierarchicalBitmap b(1);
    b.set(0);
    EXPECT_EQ(b.first(), 0U);
    EXPECT_EQ(b.last(), 0U);
    EXPECT_EQ(b.next(0), npos);
    b.clear(0);
    EXPECT_EQ(b.first(), npos);
}

TEST(Bitmap, WordBoundaries) {
    HierarchicalBitmap b(64 * 64 * 2);
    for (const std::uint32_t i : {63U, 64U, 4095U, 4096U}) b.set(i);
    EXPECT_EQ(b.next(63), 64U);
    EXPECT_EQ(b.next(64), 4095U);
    EXPECT_EQ(b.next(4095), 4096U);
    EXPECT_EQ(b.prev(4096), 4095U);
    EXPECT_EQ(b.prev(64), 63U);
    EXPECT_EQ(b.prev(63), npos);
}

// Compares every query with std::set across one to four layers.
TEST(Bitmap, AgreesWithStdSet) {
    for (const std::uint32_t size : {1U, 63U, 64U, 65U, 4096U, 4097U, 300000U}) {
        HierarchicalBitmap b(size);
        std::set<std::uint32_t> model;
        Random random(size);
        for (int step = 0; step < 20000; ++step) {
            const auto i = static_cast<std::uint32_t>(random.below(size));
            if (random.chance(50)) {
                b.set(i);
                model.insert(i);
            } else {
                // Remove a real member so that the set keeps emptying out.
                const auto it = model.lower_bound(i);
                const std::uint32_t victim = it == model.end() ? i : *it;
                b.clear(victim);
                model.erase(victim);
            }
            const auto q = static_cast<std::uint32_t>(random.below(size));
            const auto above = model.upper_bound(q);
            const auto below = model.lower_bound(q);
            ASSERT_EQ(b.test(q), model.contains(q));
            ASSERT_EQ(b.first(), model.empty() ? npos : *model.begin());
            ASSERT_EQ(b.last(), model.empty() ? npos : *model.rbegin());
            ASSERT_EQ(b.next(q), above == model.end() ? npos : *above);
            ASSERT_EQ(b.prev(q), below == model.begin() ? npos : *std::prev(below));
        }
    }
}

} // namespace
} // namespace me
