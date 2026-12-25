// One named test per rule in spec section 5, run against both engines. After
// every command the full invariant check and the event auditor run too.
#include <gtest/gtest.h>

#include <limits>
#include <optional>

#include "support/auditor.h"
#include "support/inspector.h"

namespace me {
namespace {

struct Recorder {
    std::vector<Event> events;
    void onEvent(const Event& e) noexcept { events.push_back(e); }
};

constexpr std::uint32_t kSymbol = 7;
constexpr std::uint32_t kOtherSymbol = 8;
constexpr Price kMin = 100;
constexpr Price kMax = 300;
constexpr std::uint32_t kCapacity = 8;

EngineConfig testConfig() {
    return EngineConfig{{{kSymbol, kMin, kMax}, {kOtherSymbol, -50, 50}}, kCapacity, 1};
}

Command limit(std::uint32_t client, std::uint32_t id, Side side, Price price, Quantity quantity,
              TimeInForce tif = TimeInForce::GTC, std::uint8_t flags = 0) {
    Command c;
    c.clientId = client;
    c.clientOrderId = id;
    c.symbolId = kSymbol;
    c.side = side;
    c.price = price;
    c.quantity = quantity;
    c.timeInForce = tif;
    c.flags = flags;
    return c;
}
Command market(std::uint32_t client, std::uint32_t id, Side side, Quantity quantity,
               TimeInForce tif = TimeInForce::IOC) {
    Command c = limit(client, id, side, 0, quantity, tif);
    c.orderType = OrderType::Market;
    return c;
}
Command cancel(std::uint32_t client, std::uint32_t id) {
    Command c = limit(client, id, Side::Buy, 0, 0);
    c.type = CommandType::Cancel;
    return c;
}
Command modify(std::uint32_t client, std::uint32_t id, Price price, Quantity total) {
    Command c = limit(client, id, Side::Buy, price, total);
    c.type = CommandType::Modify;
    return c;
}

template <typename Engine> class Rules : public ::testing::Test {
protected:
    // Runs one command and returns its events without market data.
    std::vector<Event> run(Command c) {
        c.sequence = ++sequence_;
        recorder_.events.clear();
        engine_.onCommand(c);
        all_ = recorder_.events;
        EXPECT_EQ(EngineInspector::check(engine_), "");
        EXPECT_EQ(auditor_.onCommand(c, all_), "");
        EXPECT_EQ(auditor_.openOrders(), engine_.restingOrders());
        std::vector<Event> orderEvents;
        for (const Event& e : all_)
            if (e.type != EventType::TopOfBook && e.type != EventType::LevelUpdate)
                orderEvents.push_back(e);
        return orderEvents;
    }

    void expectRejected(const Command& c, RejectReason reason) {
        const std::uint32_t before = engine_.restingOrders();
        const auto events = run(c);
        ASSERT_EQ(events.size(), 1U);
        EXPECT_EQ(events[0].type, EventType::Rejected);
        EXPECT_EQ(static_cast<RejectReason>(events[0].reason), reason);
        EXPECT_EQ(events[0].order.clientId, c.clientId);
        EXPECT_EQ(events[0].order.clientOrderId, c.clientOrderId);
        EXPECT_EQ(all_.size(), 1U) << "a rejection must not touch market data";
        EXPECT_EQ(engine_.restingOrders(), before);
    }

    static void expectTrade(const Event& e, std::uint32_t makerId, Price price, Quantity quantity) {
        ASSERT_EQ(e.type, EventType::Trade);
        EXPECT_EQ(e.trade.makerOrderId, makerId);
        EXPECT_EQ(e.trade.price, price);
        EXPECT_EQ(e.trade.quantity, quantity);
    }
    static void expectCancelled(const Event& e, CancelReason reason, Quantity quantity) {
        ASSERT_EQ(e.type, EventType::Cancelled);
        EXPECT_EQ(static_cast<CancelReason>(e.reason), reason);
        EXPECT_EQ(e.order.quantity, quantity);
        EXPECT_EQ(e.order.remaining, 0U);
    }

    std::optional<Event> marketData(EventType type) const {
        std::optional<Event> last;
        for (const Event& e : all_)
            if (e.type == type) last = e;
        return last;
    }

    Recorder recorder_;
    Engine engine_{testConfig(), recorder_};
    Auditor auditor_;
    std::vector<Event> all_;
    std::uint64_t sequence_ = 0;
};

using Engines = ::testing::Types<MatchingEngine<Recorder>, ref::ReferenceEngine<Recorder>>;
TYPED_TEST_SUITE(Rules, Engines);

// --- order types ---

TYPED_TEST(Rules, LimitGtcRestsWhenNothingCrosses) {
    const auto events = this->run(limit(1, 1, Side::Buy, 200, 10));
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].type, EventType::Accepted);
    EXPECT_EQ(events[0].order.remaining, 10U);
    EXPECT_EQ(this->engine_.restingOrders(), 1U);
}

TYPED_TEST(Rules, LimitGtcMatchesThenRestsTheRemainder) {
    this->run(limit(1, 1, Side::Sell, 200, 4));
    const auto events = this->run(limit(2, 2, Side::Buy, 200, 10));
    ASSERT_EQ(events.size(), 2U);
    this->expectTrade(events[1], 1, 200, 4);
    EXPECT_EQ(events[1].trade.takerRemaining, 6U);
    EXPECT_EQ(events[1].trade.makerRemaining, 0U);
    EXPECT_EQ(this->engine_.restingOrders(), 1U);
}

TYPED_TEST(Rules, LimitIocCancelsTheRemainder) {
    this->run(limit(1, 1, Side::Sell, 200, 4));
    const auto events = this->run(limit(2, 2, Side::Buy, 200, 10, TimeInForce::IOC));
    ASSERT_EQ(events.size(), 3U);
    this->expectTrade(events[1], 1, 200, 4);
    this->expectCancelled(events[2], CancelReason::IocRemainder, 6);
    EXPECT_EQ(this->engine_.restingOrders(), 0U);
}

TYPED_TEST(Rules, LimitIocOnEmptyBookIsCancelled) {
    const auto events = this->run(limit(1, 1, Side::Buy, 200, 10, TimeInForce::IOC));
    ASSERT_EQ(events.size(), 2U);
    this->expectCancelled(events[1], CancelReason::IocRemainder, 10);
}

TYPED_TEST(Rules, FokFillsAtExactlyTheAvailableQuantity) {
    this->run(limit(1, 1, Side::Sell, 200, 4));
    this->run(limit(1, 2, Side::Sell, 201, 6));
    this->run(limit(1, 3, Side::Sell, 202, 50)); // beyond the limit, must not count
    const auto events = this->run(limit(2, 9, Side::Buy, 201, 10, TimeInForce::FOK));
    ASSERT_EQ(events.size(), 3U);
    this->expectTrade(events[1], 1, 200, 4);
    this->expectTrade(events[2], 2, 201, 6);
}

TYPED_TEST(Rules, FokOneAboveTheAvailableQuantityChangesNothing) {
    this->run(limit(1, 1, Side::Sell, 200, 4));
    this->run(limit(1, 2, Side::Sell, 201, 6));
    this->run(limit(1, 3, Side::Sell, 202, 50));
    const auto events = this->run(limit(2, 9, Side::Buy, 201, 11, TimeInForce::FOK));
    ASSERT_EQ(events.size(), 2U);
    EXPECT_EQ(events[0].type, EventType::Accepted);
    this->expectCancelled(events[1], CancelReason::FokNotFillable, 11);
    EXPECT_FALSE(this->marketData(EventType::LevelUpdate).has_value());
    EXPECT_EQ(this->engine_.restingOrders(), 3U);
}

TYPED_TEST(Rules, MarketIocTradesAtAnyPriceAndCancelsTheRemainder) {
    this->run(limit(1, 1, Side::Buy, kMin, 4));
    this->run(limit(1, 2, Side::Buy, kMax, 4));
    const auto events = this->run(market(2, 9, Side::Sell, 10));
    ASSERT_EQ(events.size(), 4U);
    this->expectTrade(events[1], 2, kMax, 4);
    this->expectTrade(events[2], 1, kMin, 4);
    this->expectCancelled(events[3], CancelReason::IocRemainder, 2);
}

TYPED_TEST(Rules, MarketFokFillsCompletelyOrNotAtAll) {
    this->run(limit(1, 1, Side::Sell, kMin, 4));
    this->run(limit(1, 2, Side::Sell, kMax, 4));
    auto events = this->run(market(2, 8, Side::Buy, 9, TimeInForce::FOK));
    ASSERT_EQ(events.size(), 2U);
    this->expectCancelled(events[1], CancelReason::FokNotFillable, 9);
    events = this->run(market(2, 9, Side::Buy, 8, TimeInForce::FOK));
    ASSERT_EQ(events.size(), 3U);
    EXPECT_EQ(this->engine_.restingOrders(), 0U);
}

TYPED_TEST(Rules, MarketOnEmptyBookIsCancelled) {
    const auto events = this->run(market(1, 1, Side::Buy, 10));
    ASSERT_EQ(events.size(), 2U);
    this->expectCancelled(events[1], CancelReason::IocRemainder, 10);
}

TYPED_TEST(Rules, MarketIgnoresItsPriceField) {
    this->run(limit(1, 1, Side::Sell, 200, 4));
    Command c = market(2, 2, Side::Buy, 4);
    c.price = std::numeric_limits<Price>::min();
    const auto events = this->run(c);
    ASSERT_EQ(events.size(), 2U);
    this->expectTrade(events[1], 1, 200, 4);
}

// --- post-only ---

TYPED_TEST(Rules, PostOnlyRestsWhenItWouldNotTrade) {
    this->run(limit(1, 1, Side::Sell, 200, 4));
    this->run(limit(2, 2, Side::Buy, 199, 4, TimeInForce::GTC, kFlagPostOnly));
    EXPECT_EQ(this->engine_.restingOrders(), 2U);
}

TYPED_TEST(Rules, PostOnlyIsRejectedWhenItWouldTrade) {
    this->run(limit(1, 1, Side::Sell, 200, 4));
    this->expectRejected(limit(2, 2, Side::Buy, 200, 4, TimeInForce::GTC, kFlagPostOnly),
                         RejectReason::PostOnlyWouldTrade);
}

// --- matching ---

TYPED_TEST(Rules, BestPriceTradesFirst) {
    this->run(limit(1, 1, Side::Sell, 202, 1));
    this->run(limit(1, 2, Side::Sell, 200, 1));
    this->run(limit(1, 3, Side::Sell, 201, 1));
    const auto events = this->run(limit(2, 9, Side::Buy, 210, 3));
    ASSERT_EQ(events.size(), 4U);
    this->expectTrade(events[1], 2, 200, 1);
    this->expectTrade(events[2], 3, 201, 1);
    this->expectTrade(events[3], 1, 202, 1);
}

TYPED_TEST(Rules, OldestOrderTradesFirstAtOnePrice) {
    this->run(limit(1, 1, Side::Buy, 200, 5));
    this->run(limit(2, 2, Side::Buy, 200, 5));
    this->run(limit(3, 3, Side::Buy, 200, 5));
    const auto events = this->run(limit(4, 9, Side::Sell, 200, 7));
    ASSERT_EQ(events.size(), 3U);
    this->expectTrade(events[1], 1, 200, 5);
    this->expectTrade(events[2], 2, 200, 2);
    EXPECT_EQ(events[2].trade.makerRemaining, 3U);
}

TYPED_TEST(Rules, TradesHappenAtTheRestingPrice) {
    this->run(limit(1, 1, Side::Buy, 250, 5));
    const auto events = this->run(limit(2, 2, Side::Sell, 120, 5));
    ASSERT_EQ(events.size(), 2U);
    this->expectTrade(events[1], 1, 250, 5);
}

TYPED_TEST(Rules, PartialFillKeepsPriority) {
    this->run(limit(1, 1, Side::Buy, 200, 5));
    this->run(limit(2, 2, Side::Buy, 200, 5));
    this->run(limit(3, 8, Side::Sell, 200, 2));
    const auto events = this->run(limit(3, 9, Side::Sell, 200, 4));
    ASSERT_EQ(events.size(), 3U);
    this->expectTrade(events[1], 1, 200, 3);
    this->expectTrade(events[2], 2, 200, 1);
}

TYPED_TEST(Rules, OneTickApartDoesNotTrade) {
    this->run(limit(1, 1, Side::Sell, 201, 5));
    this->run(limit(2, 2, Side::Buy, 200, 5));
    EXPECT_EQ(this->engine_.restingOrders(), 2U);
}

TYPED_TEST(Rules, SymbolsHaveSeparateBooks) {
    this->run(limit(1, 1, Side::Sell, 200, 5));
    Command c = limit(2, 2, Side::Buy, 50, 5);
    c.symbolId = kOtherSymbol;
    const auto events = this->run(c);
    EXPECT_EQ(events.size(), 1U);
    EXPECT_EQ(this->engine_.restingOrders(), 2U);
}

// --- cancel ---

TYPED_TEST(Rules, CancelRemovesOnlyTheRemainingQuantity) {
    this->run(limit(1, 1, Side::Buy, 200, 10));
    this->run(limit(2, 2, Side::Sell, 200, 3));
    const auto events = this->run(cancel(1, 1));
    ASSERT_EQ(events.size(), 1U);
    this->expectCancelled(events[0], CancelReason::Requested, 7);
    EXPECT_EQ(this->engine_.restingOrders(), 0U);
}

TYPED_TEST(Rules, CancelFromTheMiddleKeepsTheQueue) {
    this->run(limit(1, 1, Side::Buy, 200, 1));
    this->run(limit(1, 2, Side::Buy, 200, 1));
    this->run(limit(1, 3, Side::Buy, 200, 1));
    this->run(cancel(1, 2));
    const auto events = this->run(limit(2, 9, Side::Sell, 200, 2));
    ASSERT_EQ(events.size(), 3U);
    this->expectTrade(events[1], 1, 200, 1);
    this->expectTrade(events[2], 3, 200, 1);
}

TYPED_TEST(Rules, CancelUnknownOrderIsRejected) {
    this->expectRejected(cancel(1, 1), RejectReason::UnknownOrder);
}

TYPED_TEST(Rules, CancelFinishedOrderIsRejected) {
    this->run(limit(1, 1, Side::Buy, 200, 5));
    this->run(limit(2, 2, Side::Sell, 200, 5));
    this->expectRejected(cancel(1, 1), RejectReason::UnknownOrder);
}

TYPED_TEST(Rules, CancelIsScopedToTheClient) {
    this->run(limit(1, 1, Side::Buy, 200, 5));
    this->expectRejected(cancel(2, 1), RejectReason::UnknownOrder);
}

TYPED_TEST(Rules, CancelOnTheWrongSymbolIsRejected) {
    this->run(limit(1, 1, Side::Buy, 200, 5));
    Command c = cancel(1, 1);
    c.symbolId = kOtherSymbol;
    this->expectRejected(c, RejectReason::UnknownOrder);
}

// --- modify ---

TYPED_TEST(Rules, ModifyReducingQuantityKeepsPriority) {
    this->run(limit(1, 1, Side::Buy, 200, 10));
    this->run(limit(2, 2, Side::Buy, 200, 10));
    const auto modified = this->run(modify(1, 1, 200, 5));
    ASSERT_EQ(modified.size(), 1U);
    EXPECT_EQ(modified[0].type, EventType::Modified);
    EXPECT_EQ(modified[0].order.remaining, 5U);
    const auto events = this->run(limit(3, 9, Side::Sell, 200, 6));
    ASSERT_EQ(events.size(), 3U);
    this->expectTrade(events[1], 1, 200, 5);
    this->expectTrade(events[2], 2, 200, 1);
}

TYPED_TEST(Rules, ModifyToTheSameValuesKeepsPriority) {
    this->run(limit(1, 1, Side::Buy, 200, 10));
    this->run(limit(2, 2, Side::Buy, 200, 10));
    this->run(modify(1, 1, 200, 10));
    EXPECT_FALSE(this->marketData(EventType::LevelUpdate).has_value());
    const auto events = this->run(limit(3, 9, Side::Sell, 200, 1));
    ASSERT_EQ(events.size(), 2U);
    this->expectTrade(events[1], 1, 200, 1);
}

TYPED_TEST(Rules, ModifyIncreasingQuantityLosesPriority) {
    this->run(limit(1, 1, Side::Buy, 200, 10));
    this->run(limit(2, 2, Side::Buy, 200, 10));
    this->run(modify(1, 1, 200, 11));
    const auto events = this->run(limit(3, 9, Side::Sell, 200, 11));
    ASSERT_EQ(events.size(), 3U);
    this->expectTrade(events[1], 2, 200, 10);
    this->expectTrade(events[2], 1, 200, 1);
}

TYPED_TEST(Rules, ModifyPriceLosesPriorityEvenWhenMovedBack) {
    this->run(limit(1, 1, Side::Buy, 200, 10));
    this->run(limit(2, 2, Side::Buy, 200, 10));
    this->run(modify(1, 1, 199, 10));
    this->run(modify(1, 1, 200, 10));
    const auto events = this->run(limit(3, 9, Side::Sell, 200, 1));
    ASSERT_EQ(events.size(), 2U);
    this->expectTrade(events[1], 2, 200, 1);
}

TYPED_TEST(Rules, ModifyToACrossingPriceTradesImmediately) {
    this->run(limit(1, 1, Side::Sell, 205, 4));
    this->run(limit(2, 2, Side::Buy, 200, 10));
    const auto events = this->run(modify(2, 2, 206, 10));
    ASSERT_EQ(events.size(), 2U);
    EXPECT_EQ(events[0].type, EventType::Modified);
    this->expectTrade(events[1], 1, 205, 4);
    EXPECT_EQ(events[1].trade.takerRemaining, 6U);
    EXPECT_EQ(this->engine_.restingOrders(), 1U);
}

TYPED_TEST(Rules, ModifyThatFillsCompletelyLeavesNothing) {
    this->run(limit(1, 1, Side::Sell, 205, 20));
    this->run(limit(2, 2, Side::Buy, 200, 10));
    this->run(modify(2, 2, 205, 10));
    EXPECT_EQ(this->engine_.restingOrders(), 1U);
    this->expectRejected(cancel(2, 2), RejectReason::UnknownOrder);
}

TYPED_TEST(Rules, ModifyTotalIncludesAFillThatCrossedInFlight) {
    this->run(limit(1, 1, Side::Buy, 200, 10));
    this->run(limit(2, 2, Side::Sell, 200, 4)); // fills before the modify arrives
    const auto events = this->run(modify(1, 1, 200, 7));
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].order.quantity, 7U);
    EXPECT_EQ(events[0].order.remaining, 3U);
}

TYPED_TEST(Rules, FilledQuantitySurvivesARequeue) {
    this->run(limit(1, 1, Side::Buy, 200, 10));
    this->run(limit(2, 2, Side::Sell, 200, 4));
    this->run(modify(1, 1, 201, 12));           // 4 filled, 8 open
    this->run(limit(2, 3, Side::Sell, 201, 5)); // 9 filled, 3 open
    const auto events = this->run(modify(1, 1, 201, 9));
    ASSERT_EQ(events.size(), 1U);
    this->expectCancelled(events[0], CancelReason::ModifiedToFilled, 3);
}

TYPED_TEST(Rules, ModifyToTheFilledQuantityCancels) {
    this->run(limit(1, 1, Side::Buy, 200, 10));
    this->run(limit(2, 2, Side::Sell, 200, 4));
    const auto events = this->run(modify(1, 1, 250, 4));
    ASSERT_EQ(events.size(), 1U);
    this->expectCancelled(events[0], CancelReason::ModifiedToFilled, 6);
}

TYPED_TEST(Rules, ModifyPostOnlyToACrossingPriceIsRejectedAndLeavesTheOrder) {
    this->run(limit(1, 1, Side::Sell, 205, 4));
    this->run(limit(2, 2, Side::Buy, 200, 10, TimeInForce::GTC, kFlagPostOnly));
    this->run(limit(3, 3, Side::Buy, 200, 10));
    this->expectRejected(modify(2, 2, 205, 10), RejectReason::PostOnlyWouldTrade);
    const auto events = this->run(limit(4, 9, Side::Sell, 200, 1));
    ASSERT_EQ(events.size(), 2U);
    this->expectTrade(events[1], 2, 200, 1); // still first in the queue
}

TYPED_TEST(Rules, PostOnlySurvivesAModify) {
    this->run(limit(1, 1, Side::Sell, 205, 4));
    this->run(limit(2, 2, Side::Buy, 200, 10, TimeInForce::GTC, kFlagPostOnly));
    this->run(modify(2, 2, 204, 10));
    this->expectRejected(modify(2, 2, 205, 10), RejectReason::PostOnlyWouldTrade);
}

TYPED_TEST(Rules, ModifyUnknownOrderIsRejected) {
    this->expectRejected(modify(1, 1, 200, 10), RejectReason::UnknownOrder);
}

TYPED_TEST(Rules, ModifyToZeroIsRejected) {
    this->run(limit(1, 1, Side::Buy, 200, 10));
    this->expectRejected(modify(1, 1, 200, 0), RejectReason::InvalidQuantity);
}

TYPED_TEST(Rules, ModifyOutsideTheRangeIsRejected) {
    this->run(limit(1, 1, Side::Buy, 200, 10));
    this->expectRejected(modify(1, 1, kMax + 1, 10), RejectReason::PriceOutOfRange);
}

// --- identity ---

TYPED_TEST(Rules, DuplicateLiveOrderIdIsRejected) {
    this->run(limit(1, 1, Side::Buy, 200, 10));
    this->expectRejected(limit(1, 1, Side::Buy, 201, 10), RejectReason::DuplicateOrderId);
    Command other = limit(1, 1, Side::Buy, 0, 10);
    other.symbolId = kOtherSymbol;
    this->expectRejected(other, RejectReason::DuplicateOrderId);
}

TYPED_TEST(Rules, TwoClientsMayUseTheSameOrderId) {
    this->run(limit(1, 1, Side::Buy, 200, 10));
    this->run(limit(2, 1, Side::Buy, 200, 10));
    EXPECT_EQ(this->engine_.restingOrders(), 2U);
}

TYPED_TEST(Rules, FinishedOrderIdCanBeReused) {
    this->run(limit(1, 1, Side::Buy, 200, 5));
    this->run(limit(2, 2, Side::Sell, 200, 5)); // filled
    this->run(limit(1, 1, Side::Buy, 200, 5));
    this->run(cancel(1, 1)); // cancelled
    const auto events = this->run(limit(1, 1, Side::Buy, 200, 5));
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].type, EventType::Accepted);
}

TYPED_TEST(Rules, ExtremeIdsAreOrdinary) {
    constexpr std::uint32_t kMaxId = std::numeric_limits<std::uint32_t>::max();
    this->run(limit(0, 0, Side::Buy, 200, 5));
    this->run(limit(kMaxId, kMaxId, Side::Buy, 200, 5));
    this->run(cancel(0, 0));
    this->run(cancel(kMaxId, kMaxId));
    EXPECT_EQ(this->engine_.restingOrders(), 0U);
}

// --- validation: one test per remaining reason ---

TYPED_TEST(Rules, RejectsUnknownCommandType) {
    Command c = limit(1, 1, Side::Buy, 200, 1);
    c.type = static_cast<CommandType>(99);
    this->expectRejected(c, RejectReason::InvalidCommand);
}
TYPED_TEST(Rules, RejectsUnknownSymbol) {
    Command c = limit(1, 1, Side::Buy, 200, 1);
    c.symbolId = 999;
    this->expectRejected(c, RejectReason::UnknownSymbol);
}
TYPED_TEST(Rules, RejectsInvalidSide) {
    this->expectRejected(limit(1, 1, static_cast<Side>(2), 200, 1), RejectReason::InvalidSide);
}
TYPED_TEST(Rules, RejectsInvalidOrderType) {
    Command c = limit(1, 1, Side::Buy, 200, 1);
    c.orderType = static_cast<OrderType>(2);
    this->expectRejected(c, RejectReason::InvalidOrderType);
}
TYPED_TEST(Rules, RejectsInvalidTimeInForce) {
    this->expectRejected(limit(1, 1, Side::Buy, 200, 1, static_cast<TimeInForce>(3)),
                         RejectReason::InvalidTimeInForce);
}
TYPED_TEST(Rules, RejectsUnknownFlags) {
    this->expectRejected(limit(1, 1, Side::Buy, 200, 1, TimeInForce::GTC, 0x02),
                         RejectReason::InvalidFlags);
}
TYPED_TEST(Rules, RejectsZeroQuantity) {
    this->expectRejected(limit(1, 1, Side::Buy, 200, 0), RejectReason::InvalidQuantity);
}
TYPED_TEST(Rules, RejectsMarketGtc) {
    this->expectRejected(market(1, 1, Side::Buy, 1, TimeInForce::GTC), RejectReason::MarketGtc);
}
TYPED_TEST(Rules, RejectsPostOnlyOnAnythingButLimitGtc) {
    this->expectRejected(limit(1, 1, Side::Buy, 200, 1, TimeInForce::IOC, kFlagPostOnly),
                         RejectReason::PostOnlyNotAllowed);
    Command c = market(1, 1, Side::Buy, 1);
    c.flags = kFlagPostOnly;
    this->expectRejected(c, RejectReason::PostOnlyNotAllowed);
}
TYPED_TEST(Rules, AcceptsBothEndsOfTheRangeAndRejectsOneBeyond) {
    this->run(limit(1, 1, Side::Buy, kMin, 1));
    this->run(limit(1, 2, Side::Sell, kMax, 1));
    EXPECT_EQ(this->engine_.restingOrders(), 2U);
    this->expectRejected(limit(1, 3, Side::Buy, kMin - 1, 1), RejectReason::PriceOutOfRange);
    this->expectRejected(limit(1, 4, Side::Sell, kMax + 1, 1), RejectReason::PriceOutOfRange);
    this->expectRejected(limit(1, 5, Side::Buy, std::numeric_limits<Price>::max(), 1),
                         RejectReason::PriceOutOfRange);
    this->expectRejected(limit(1, 6, Side::Buy, std::numeric_limits<Price>::min(), 1),
                         RejectReason::PriceOutOfRange);
}

TYPED_TEST(Rules, FullPoolRejectsRestingOrdersButStillTrades) {
    for (std::uint32_t i = 0; i < kCapacity; ++i) this->run(limit(1, i, Side::Buy, 200, 1));
    this->expectRejected(limit(2, 1, Side::Buy, 200, 1), RejectReason::BookFull);
    // Even one that would trade: whether it rests is not known in advance.
    this->expectRejected(limit(2, 1, Side::Sell, 200, 1), RejectReason::BookFull);
    // A modify reuses its own slot, and an IOC never needs one.
    this->run(modify(1, 0, 201, 2));
    EXPECT_EQ(this->engine_.restingOrders(), kCapacity);
    const auto events = this->run(limit(2, 1, Side::Sell, 200, 3, TimeInForce::IOC));
    EXPECT_EQ(events.size(), 3U);
    const auto accepted = this->run(limit(2, 1, Side::Buy, 200, 1));
    EXPECT_EQ(accepted[0].type, EventType::Accepted);
}

// --- market data ---

TYPED_TEST(Rules, LevelTotalsAreWiderThanOneOrder) {
    constexpr Quantity kHuge = std::numeric_limits<Quantity>::max();
    this->run(limit(1, 1, Side::Buy, 200, kHuge));
    this->run(limit(1, 2, Side::Buy, 200, kHuge));
    const auto level = this->marketData(EventType::LevelUpdate);
    ASSERT_TRUE(level.has_value());
    EXPECT_EQ(level->level.quantity, 2ULL * kHuge);
    EXPECT_EQ(level->level.orderCount, 2U);
    const auto events = this->run(market(2, 9, Side::Sell, kHuge, TimeInForce::FOK));
    EXPECT_EQ(events.size(), 2U);
}

TYPED_TEST(Rules, TopOfBookIsPublishedOnlyWhenItChanges) {
    this->run(limit(1, 1, Side::Buy, 200, 5));
    const auto top = this->marketData(EventType::TopOfBook);
    ASSERT_TRUE(top.has_value());
    EXPECT_EQ(top->top.bidPrice, 200);
    EXPECT_EQ(top->top.bidQuantity, 5U);
    EXPECT_EQ(top->top.askQuantity, 0U);
    this->run(limit(1, 2, Side::Buy, 199, 5));
    EXPECT_FALSE(this->marketData(EventType::TopOfBook).has_value());
}

TYPED_TEST(Rules, ConfigIsValidatedAtStartup) {
    Recorder sink;
    const auto build = [&](EngineConfig c) { const TypeParam engine(c, sink); };
    EXPECT_THROW(build({{}, 8, 0}), std::invalid_argument);
    EXPECT_THROW(build({{{1, 10, 9}}, 8, 0}), std::invalid_argument);
    EXPECT_THROW(build({{{1, 0, 9}, {1, 0, 9}}, 8, 0}), std::invalid_argument);
    EXPECT_THROW(build({{{1, 0, 9}}, 0, 0}), std::invalid_argument);
    EXPECT_THROW(
        build({{{1, std::numeric_limits<Price>::min(), std::numeric_limits<Price>::max()}}, 8, 0}),
        std::invalid_argument);
}

} // namespace
} // namespace me
