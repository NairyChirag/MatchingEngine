#include <gtest/gtest.h>

#include <unordered_map>
#include <vector>

#include "core/order_map.h"
#include "core/order_pool.h"
#include "core/random.h"

namespace me {
namespace {

// The map with the array of keys that the order pool would hold.
struct Fixture {
    OrderMap map;
    std::vector<OrderKey> keys;
    Fixture(std::uint32_t capacity, std::uint64_t seed) : map(capacity, seed), keys(capacity) {}
    void insert(OrderKey key, OrderIndex value) {
        keys[value] = key;
        map.insert(key, value);
    }
    [[nodiscard]] OrderIndex find(OrderKey key) const {
        return map.find(key, [this](OrderIndex i) { return keys[i]; });
    }
};

TEST(OrderMap, FindsWhatWasInserted) {
    Fixture f(4, 0);
    EXPECT_EQ(f.find(1), kNullOrder);
    f.insert(1, 3);
    EXPECT_EQ(f.find(1), 3U);
    EXPECT_EQ(f.find(2), kNullOrder);
    f.map.erase(1, 3);
    EXPECT_EQ(f.find(1), kNullOrder);
    EXPECT_EQ(f.map.size(), 0U);
}

TEST(OrderMap, EveryKeyValueIsLegal) {
    Fixture f(4, 0);
    f.insert(0, 1);
    f.insert(UINT64_MAX, 2);
    EXPECT_EQ(f.find(0), 1U);
    EXPECT_EQ(f.find(UINT64_MAX), 2U);
}

// Two keys with the same 32-bit tag must still be told apart. At 200,000 keys
// about five such pairs are expected.
TEST(OrderMap, EqualTagsAreNotConfused) {
    constexpr std::uint32_t kKeys = 200000;
    Fixture f(kKeys, 9);
    for (std::uint32_t i = 0; i < kKeys; ++i) f.insert(i * 7919ULL, i);
    for (std::uint32_t i = 0; i < kKeys; ++i) ASSERT_EQ(f.find(i * 7919ULL), i);
}

// Small tables force collisions and wrap-around, where backward shifting is
// easy to get wrong.
TEST(OrderMap, AgreesWithStdMapUnderChurn) {
    for (const std::uint32_t capacity : {1U, 2U, 7U, 64U, 1000U})
        for (std::uint64_t seed = 0; seed < 5; ++seed) {
            Fixture f(capacity, seed);
            std::unordered_map<OrderKey, OrderIndex> model;
            std::vector<OrderIndex> unused;
            for (OrderIndex i = 0; i < capacity; ++i) unused.push_back(i);
            Random random(seed + capacity);
            for (std::uint32_t step = 0; step < 30000; ++step) {
                const OrderKey key = random.below(capacity * 3ULL);
                if (const auto it = model.find(key); it != model.end()) {
                    f.map.erase(key, it->second);
                    unused.push_back(it->second);
                    model.erase(it);
                } else if (!unused.empty()) {
                    f.insert(key, unused.back());
                    model[key] = unused.back();
                    unused.pop_back();
                }
                ASSERT_EQ(f.map.size(), model.size());
                const OrderKey probe = random.below(capacity * 3ULL);
                const auto it = model.find(probe);
                ASSERT_EQ(f.find(probe), it == model.end() ? kNullOrder : it->second);
            }
            for (const auto& [key, value] : model) ASSERT_EQ(f.find(key), value);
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
