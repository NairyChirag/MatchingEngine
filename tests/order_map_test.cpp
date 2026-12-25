#include <gtest/gtest.h>

#include <unordered_map>

#include "core/order_map.h"
#include "core/order_pool.h"
#include "core/random.h"

namespace me {
namespace {

TEST(OrderMap, FindsWhatWasInserted) {
    OrderMap map(4, 0);
    EXPECT_EQ(map.find(1), kNullOrder);
    map.insert(1, 10);
    EXPECT_EQ(map.find(1), 10U);
    EXPECT_TRUE(map.erase(1));
    EXPECT_FALSE(map.erase(1));
    EXPECT_EQ(map.find(1), kNullOrder);
    EXPECT_EQ(map.size(), 0U);
}

TEST(OrderMap, EveryKeyValueIsLegal) {
    OrderMap map(4, 0);
    map.insert(0, 1);
    map.insert(UINT64_MAX, 2);
    EXPECT_EQ(map.find(0), 1U);
    EXPECT_EQ(map.find(UINT64_MAX), 2U);
}

// Small tables force collisions and wrap-around, where backward shifting is
// easy to get wrong.
TEST(OrderMap, AgreesWithStdMapUnderChurn) {
    for (const std::uint32_t capacity : {1U, 2U, 7U, 64U, 1000U})
        for (std::uint64_t seed = 0; seed < 5; ++seed) {
            OrderMap map(capacity, seed);
            std::unordered_map<OrderKey, OrderIndex> model;
            Random random(seed + capacity);
            for (std::uint32_t step = 0; step < 30000; ++step) {
                const OrderKey key = random.below(capacity * 3ULL);
                if (model.contains(key)) {
                    ASSERT_TRUE(map.erase(key));
                    model.erase(key);
                } else if (model.size() < capacity) {
                    map.insert(key, step);
                    model[key] = step;
                }
                ASSERT_EQ(map.size(), model.size());
                const OrderKey probe = random.below(capacity * 3ULL);
                const auto it = model.find(probe);
                ASSERT_EQ(map.find(probe), it == model.end() ? kNullOrder : it->second);
            }
            for (const auto& [key, value] : model) ASSERT_EQ(map.find(key), value);
        }
}

TEST(OrderPool, HandsOutEachSlotOnceThenNull) {
    OrderPool pool(3);
    const OrderIndex a = pool.allocate();
    const OrderIndex b = pool.allocate();
    const OrderIndex c = pool.allocate();
    EXPECT_NE(a, b);
    EXPECT_NE(b, c);
    EXPECT_NE(a, c);
    EXPECT_EQ(pool.freeCount(), 0U);
    EXPECT_EQ(pool.allocate(), kNullOrder);
    EXPECT_EQ(pool.freeCount(), 0U);
}

TEST(OrderPool, ReusesTheLastReleasedSlotFirst) {
    OrderPool pool(3);
    const OrderIndex a = pool.allocate();
    const OrderIndex b = pool.allocate();
    pool.release(a);
    pool.release(b);
    EXPECT_EQ(pool.allocate(), b);
    EXPECT_EQ(pool.allocate(), a);
}

} // namespace
} // namespace me
