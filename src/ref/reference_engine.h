// The test oracle: the same rules as core/matching_engine.h, written for
// reading rather than speed, on standard containers. It shares only the domain
// types and config with the fast engine, so a bug would have to be made twice
// to go unnoticed.
#pragma once

#include <algorithm>
#include <cstdint>
#include <list>
#include <map>
#include <unordered_map>
#include <vector>

#include "core/config.h"
#include "core/types.h"

namespace me {
struct EngineInspector;
}

namespace me::ref {

struct RefOrder {
    std::uint32_t clientId;
    std::uint32_t clientOrderId;
    std::uint32_t symbolId;
    Side side;
    bool postOnly;
    Price price;
    Quantity total;
    Quantity filled;
    [[nodiscard]] Quantity remaining() const { return total - filled; }
};

using Queue = std::list<RefOrder>; // front is oldest

// The total is kept and not summed on demand, so that as a benchmark baseline
// this book is slow only because of its containers.
struct RefLevel {
    Queue queue;
    LevelQuantity quantity = 0;
};
using Levels = std::map<Price, RefLevel>;

struct RefBook {
    SymbolConfig config;
    Levels bids; // best is the last key
    Levels asks; // best is the first key
    TopInfo lastTop{};
    Levels& side(Side s) { return s == Side::Buy ? bids : asks; }
};

template <typename Sink> class ReferenceEngine {
public:
    explicit ReferenceEngine(const EngineConfig& config, Sink& sink)
        : sink_(sink), capacity_(config.orderCapacity) {
        validateConfig(config);
        for (const SymbolConfig& s : config.symbols) {
            order_.push_back(s.id);
            books_[s.id].config = s;
        }
    }

    void onCommand(const Command& c) {
        commandSequence_ = c.sequence;
        const auto found = books_.find(c.symbolId);
        if (found == books_.end()) return reject(c, RejectReason::UnknownSymbol);
        RefBook& book = found->second;
        if (c.type == CommandType::NewOrder)
            newOrder(book, c);
        else if (c.type == CommandType::Cancel)
            cancelOrder(book, c);
        else if (c.type == CommandType::Modify)
            modifyOrder(book, c);
        else
            return reject(c, RejectReason::InvalidCommand);
        publishTop(book);
    }

    [[nodiscard]] std::uint32_t restingOrders() const {
        return static_cast<std::uint32_t>(live_.size());
    }
    [[nodiscard]] std::uint64_t eventCount() const { return eventSequence_; }

    // Same visiting order as MatchingEngine::forEachOrder.
    template <typename Visitor> void forEachOrder(Visitor&& visit) const {
        const auto visitQueue = [&](const Queue& queue) {
            for (const RefOrder& o : queue)
                visit(o.symbolId, o.side, o.price, o.clientId, o.clientOrderId, o.remaining(),
                      o.filled);
        };
        for (const std::uint32_t id : order_) {
            const RefBook& book = books_.at(id);
            for (auto it = book.bids.rbegin(); it != book.bids.rend(); ++it)
                visitQueue(it->second.queue);
            for (const auto& [price, level] : book.asks) visitQueue(level.queue);
        }
    }

private:
    friend struct me::EngineInspector;

    void newOrder(RefBook& book, const Command& c) {
        const bool gtc = c.timeInForce == TimeInForce::GTC;
        const bool market = c.orderType == OrderType::Market;
        const bool postOnly = (c.flags & kFlagPostOnly) != 0;

        if (!isValid(c.side)) return reject(c, RejectReason::InvalidSide);
        if (!isValid(c.orderType)) return reject(c, RejectReason::InvalidOrderType);
        if (!isValid(c.timeInForce)) return reject(c, RejectReason::InvalidTimeInForce);
        if (c.flags > kFlagPostOnly) return reject(c, RejectReason::InvalidFlags);
        if (c.quantity == 0) return reject(c, RejectReason::InvalidQuantity);
        if (market && gtc) return reject(c, RejectReason::MarketGtc);
        if (postOnly && (market || !gtc)) return reject(c, RejectReason::PostOnlyNotAllowed);
        if (!market && (c.price < book.config.minPrice || c.price > book.config.maxPrice))
            return reject(c, RejectReason::PriceOutOfRange);
        if (live_.contains(makeKey(c.clientId, c.clientOrderId)))
            return reject(c, RejectReason::DuplicateOrderId);
        if (gtc && live_.size() >= capacity_) return reject(c, RejectReason::BookFull);

        Price limit = c.price;
        if (market) limit = c.side == Side::Buy ? book.config.maxPrice : book.config.minPrice;
        if (postOnly && available(book, c.side, limit) > 0)
            return reject(c, RejectReason::PostOnlyWouldTrade);

        RefOrder order{c.clientId, c.clientOrderId,      c.symbolId, c.side,
                       postOnly,   market ? 0 : c.price, c.quantity, 0};
        emitOrder(EventType::Accepted, order, 0, order.total, order.total);

        if (c.timeInForce == TimeInForce::FOK && available(book, c.side, limit) < c.quantity) {
            emitOrder(EventType::Cancelled, order, code(CancelReason::FokNotFillable), order.total,
                      0);
            return;
        }
        match(book, order, limit);
        if (order.remaining() == 0) return;
        if (gtc)
            rest(book, order);
        else
            emitOrder(EventType::Cancelled, order, code(CancelReason::IocRemainder),
                      order.remaining(), 0);
    }

    void cancelOrder(RefBook& book, const Command& c) {
        const auto found = live_.find(makeKey(c.clientId, c.clientOrderId));
        if (found == live_.end() || found->second->symbolId != c.symbolId)
            return reject(c, RejectReason::UnknownOrder);
        const RefOrder order = takeOut(book, found->second);
        emitOrder(EventType::Cancelled, order, code(CancelReason::Requested), order.remaining(), 0);
        emitLevel(book, order.side, order.price);
    }

    void modifyOrder(RefBook& book, const Command& c) {
        if (c.quantity == 0) return reject(c, RejectReason::InvalidQuantity);
        if (c.price < book.config.minPrice || c.price > book.config.maxPrice)
            return reject(c, RejectReason::PriceOutOfRange);
        const auto found = live_.find(makeKey(c.clientId, c.clientOrderId));
        if (found == live_.end() || found->second->symbolId != c.symbolId)
            return reject(c, RejectReason::UnknownOrder);
        RefOrder& resting = *found->second;

        if (c.quantity <= resting.filled) {
            const RefOrder order = takeOut(book, found->second);
            emitOrder(EventType::Cancelled, order, code(CancelReason::ModifiedToFilled),
                      order.remaining(), 0);
            emitLevel(book, order.side, order.price);
            return;
        }
        if (c.price == resting.price && c.quantity <= resting.total) {
            const bool changed = c.quantity != resting.total;
            book.side(resting.side).at(resting.price).quantity -= resting.total - c.quantity;
            resting.total = c.quantity;
            emitOrder(EventType::Modified, resting, 0, resting.total, resting.remaining());
            if (changed) emitLevel(book, resting.side, resting.price);
            return;
        }
        if (resting.postOnly && available(book, resting.side, c.price) > 0)
            return reject(c, RejectReason::PostOnlyWouldTrade);

        const Price oldPrice = resting.price;
        RefOrder order = takeOut(book, found->second);
        order.price = c.price;
        order.total = c.quantity;
        emitOrder(EventType::Modified, order, 0, order.total, order.remaining());
        emitLevel(book, order.side, oldPrice);
        match(book, order, order.price);
        if (order.remaining() > 0) rest(book, order);
    }

    static bool acceptable(Side taker, Price limit, Price price) {
        return taker == Side::Buy ? price <= limit : price >= limit;
    }

    static Levels::iterator best(RefBook& book, Side side) {
        auto& levels = book.side(side);
        if (levels.empty()) return levels.end();
        return side == Side::Buy ? std::prev(levels.end()) : levels.begin();
    }

    // Everything the taker could trade with at its limit.
    static LevelQuantity available(RefBook& book, Side taker, Price limit) {
        LevelQuantity sum = 0;
        if (taker == Side::Buy)
            for (auto it = book.asks.begin(); it != book.asks.end() && it->first <= limit; ++it)
                sum += it->second.quantity;
        else
            for (auto it = book.bids.rbegin(); it != book.bids.rend() && it->first >= limit; ++it)
                sum += it->second.quantity;
        return sum;
    }

    void match(RefBook& book, RefOrder& taker, Price limit) {
        const Side other = opposite(taker.side);
        while (taker.remaining() > 0) {
            const auto level = best(book, other);
            if (level == book.side(other).end() || !acceptable(taker.side, limit, level->first))
                return;
            const Price price = level->first;
            Queue& queue = level->second.queue;
            while (taker.remaining() > 0 && !queue.empty()) {
                RefOrder& maker = queue.front();
                const Quantity fill = std::min(taker.remaining(), maker.remaining());
                taker.filled += fill;
                maker.filled += fill;
                level->second.quantity -= fill;
                emitTrade(taker, maker, fill);
                if (maker.remaining() == 0) {
                    live_.erase(makeKey(maker.clientId, maker.clientOrderId));
                    queue.pop_front();
                }
            }
            if (queue.empty()) book.side(other).erase(level);
            emitLevel(book, other, price);
        }
    }

    void rest(RefBook& book, const RefOrder& order) {
        RefLevel& level = book.side(order.side)[order.price];
        Queue& queue = level.queue;
        queue.push_back(order);
        level.quantity += order.remaining();
        live_[makeKey(order.clientId, order.clientOrderId)] = std::prev(queue.end());
        emitLevel(book, order.side, order.price);
    }

    RefOrder takeOut(RefBook& book, Queue::iterator it) {
        const RefOrder order = *it;
        const auto level = book.side(order.side).find(order.price);
        level->second.queue.erase(it);
        level->second.quantity -= order.remaining();
        if (level->second.queue.empty()) book.side(order.side).erase(level);
        live_.erase(makeKey(order.clientId, order.clientOrderId));
        return order;
    }

    template <typename Reason> static std::uint8_t code(Reason r) {
        return static_cast<std::uint8_t>(r);
    }

    Event event(EventType type, std::uint32_t symbolId, Side side, std::uint8_t reason) {
        Event e{};
        e.commandSequence = commandSequence_;
        e.eventSequence = ++eventSequence_;
        e.symbolId = symbolId;
        e.type = type;
        e.side = side;
        e.reason = reason;
        return e;
    }

    void emitOrder(EventType type, const RefOrder& o, std::uint8_t reason, Quantity quantity,
                   Quantity remaining) {
        Event e = event(type, o.symbolId, o.side, reason);
        e.order = OrderInfo{o.clientId, o.clientOrderId, o.price, quantity, remaining, {}};
        sink_.onEvent(e);
    }

    void reject(const Command& c, RejectReason why) {
        Event e = event(EventType::Rejected, c.symbolId, c.side, code(why));
        e.order = OrderInfo{c.clientId, c.clientOrderId, c.price, c.quantity, 0, {}};
        sink_.onEvent(e);
    }

    void emitTrade(const RefOrder& taker, const RefOrder& maker, Quantity quantity) {
        Event e = event(EventType::Trade, taker.symbolId, taker.side, 0);
        e.trade.price = maker.price;
        e.trade.quantity = quantity;
        e.trade.takerClientId = taker.clientId;
        e.trade.takerOrderId = taker.clientOrderId;
        e.trade.takerRemaining = taker.remaining();
        e.trade.makerClientId = maker.clientId;
        e.trade.makerOrderId = maker.clientOrderId;
        e.trade.makerRemaining = maker.remaining();
        sink_.onEvent(e);
    }

    void emitLevel(RefBook& book, Side side, Price price) {
        Event e = event(EventType::LevelUpdate, book.config.id, side, 0);
        e.level.price = price;
        const auto level = book.side(side).find(price);
        if (level != book.side(side).end()) {
            e.level.quantity = level->second.quantity;
            e.level.orderCount = static_cast<std::uint32_t>(level->second.queue.size());
        }
        sink_.onEvent(e);
    }

    void publishTop(RefBook& book) {
        TopInfo top{};
        if (const auto bid = best(book, Side::Buy); bid != book.bids.end()) {
            top.bidPrice = bid->first;
            top.bidQuantity = bid->second.quantity;
        }
        if (const auto ask = best(book, Side::Sell); ask != book.asks.end()) {
            top.askPrice = ask->first;
            top.askQuantity = ask->second.quantity;
        }
        if (top.bidPrice == book.lastTop.bidPrice && top.bidQuantity == book.lastTop.bidQuantity &&
            top.askPrice == book.lastTop.askPrice && top.askQuantity == book.lastTop.askQuantity)
            return;
        book.lastTop = top;
        Event e = event(EventType::TopOfBook, book.config.id, Side::Buy, 0);
        e.top = top;
        sink_.onEvent(e);
    }

    Sink& sink_;
    std::size_t capacity_;
    std::vector<std::uint32_t> order_; // configured symbol order
    std::map<std::uint32_t, RefBook> books_;
    std::unordered_map<OrderKey, Queue::iterator> live_;
    std::uint64_t commandSequence_ = 0;
    std::uint64_t eventSequence_ = 0;
};

} // namespace me::ref
