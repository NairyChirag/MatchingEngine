// Intrusive level lists on their own, without matching.
#include <gtest/gtest.h>

#include <list>
#include <vector>

#include "core/order_book.h"
#include "core/random.h"

namespace me {
namespace {

struct Fixture : ::testing::Test {
    OrderPool pool{64};
    OrderBook book{SymbolConfig{1, -10, 10}};

    OrderIndex add(Side side, Price price, Quantity quantity) {
        const OrderIndex i = pool.allocate();
        pool[i].side = side;
        pool[i].level = book.indexOf(price);
        pool[i].remaining = quantity;
        pool[i].filled = 0;
        book.pushBack(pool, i);
        return i;
    }
    std::vector<OrderIndex> queue(Side side, Price price) {
        std::vector<OrderIndex> out;
        for (auto o = book.level(side, book.indexOf(price)).head; o != kNullOrder; o = pool[o].next)
            out.push_back(o);
        return out;
    }
};

using OrderBookTest = Fixture;

TEST_F(OrderBookTest, RemoveHeadMiddleTailAndOnly) {
    const auto a = add(Side::Buy, 0, 1);
    const auto b = add(Side::Buy, 0, 2);
    const auto c = add(Side::Buy, 0, 3);
    const auto d = add(Side::Buy, 0, 4);
    book.remove(pool, b);
    EXPECT_EQ(queue(Side::Buy, 0), (std::vector{a, c, d}));
    book.remove(pool, a);
    EXPECT_EQ(queue(Side::Buy, 0), (std::vector{c, d}));
    book.remove(pool, d);
    EXPECT_EQ(queue(Side::Buy, 0), (std::vector{c}));
    EXPECT_EQ(book.level(Side::Buy, book.indexOf(0)).quantity, 3U);
    book.remove(pool, c);
    EXPECT_EQ(book.level(Side::Buy, book.indexOf(0)).count, 0U);
    EXPECT_EQ(book.best<Side::Buy>(), OrderBook::npos);
}

TEST_F(OrderBookTest, BestIsHighestBidAndLowestAsk) {
    add(Side::Buy, -10, 1);
    add(Side::Buy, -3, 1);
    add(Side::Sell, 10, 1);
    add(Side::Sell, 2, 1);
    EXPECT_EQ(book.priceOf(book.best<Side::Buy>()), -3);
    EXPECT_EQ(book.priceOf(book.best<Side::Sell>()), 2);
    EXPECT_EQ(book.priceOf(book.worse<Side::Buy>(book.best<Side::Buy>())), -10);
    EXPECT_EQ(book.priceOf(book.worse<Side::Sell>(book.best<Side::Sell>())), 10);
}

TEST_F(OrderBookTest, RandomChurnMatchesStdList) {
    std::list<OrderIndex> model;
    Random random(3);
    for (int step = 0; step < 20000; ++step) {
        if (pool.freeCount() > 0 && random.chance(50)) {
            model.push_back(add(Side::Sell, 5, 1));
        } else if (!model.empty()) {
            const auto it =
                std::next(model.begin(), static_cast<std::ptrdiff_t>(random.below(model.size())));
            book.remove(pool, *it);
            pool.release(*it);
            model.erase(it);
        }
        ASSERT_EQ(queue(Side::Sell, 5), std::vector<OrderIndex>(model.begin(), model.end()));
    }
}

} // namespace
} // namespace me
