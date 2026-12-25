// Price-time priority matching over the fast book.
//
// Deterministic: output depends only on the config and the commands so far.
// After construction, onCommand never allocates, locks or makes a system call.
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

#include "core/config.h"
#include "core/order_book.h"
#include "core/order_map.h"
#include "core/order_pool.h"
#include "core/types.h"

namespace me {

// Sink needs `void onEvent(const Event&) noexcept`. It is a template parameter
// so the call can be inlined; a virtual call could not be.
template <typename Sink> class MatchingEngine {
public:
    explicit MatchingEngine(const EngineConfig& config, Sink& sink)
        : sink_(sink), pool_((validateConfig(config), config.orderCapacity)),
          orders_(config.orderCapacity, config.hashSeed) {
        books_.reserve(config.symbols.size());
        for (const SymbolConfig& symbol : config.symbols) books_.emplace_back(symbol);
    }

    // The sink and the books refer to each other's lifetime; copying is a bug.
    MatchingEngine(const MatchingEngine&) = delete;
    MatchingEngine& operator=(const MatchingEngine&) = delete;

    void onCommand(const Command& command) noexcept {
        commandSequence_ = command.sequence;
        OrderBook* const book = findBook(command.symbolId);
        if (book == nullptr) return reject(command, RejectReason::UnknownSymbol);
        switch (command.type) {
        case CommandType::NewOrder: onNew(*book, command); break;
        case CommandType::Cancel: onCancel(*book, command); break;
        case CommandType::Modify: onModify(*book, command); break;
        default: return reject(command, RejectReason::InvalidCommand);
        }
        publishTop(*book);
    }

    // Optional hints for a command that will follow in a few steps: first the map
    // slot, then, once that has arrived, the order it points to.
    static constexpr std::size_t kPrefetchSlot = 8;
    static constexpr std::size_t kPrefetchOrder = 4;
    void prefetchSlot(const Command& c) const noexcept {
        orders_.prefetchSlot(makeKey(c.clientId, c.clientOrderId));
    }
    void prefetchOrder(const Command& c) const noexcept {
        const OrderIndex index = orders_.guess(makeKey(c.clientId, c.clientOrderId));
        if (index != kNullOrder) __builtin_prefetch(&pool_[index], 1);
    }

    [[nodiscard]] std::uint32_t restingOrders() const noexcept { return orders_.size(); }
    [[nodiscard]] std::uint64_t eventCount() const noexcept { return eventSequence_; }

    // Visits resting orders by symbol, side, best price first, oldest first.
    template <typename Visitor> void forEachOrder(Visitor&& visit) const {
        for (const OrderBook& book : books_) {
            visitSide<Side::Buy>(book, visit);
            visitSide<Side::Sell>(book, visit);
        }
    }

private:
    friend struct EngineInspector; // tests check invariants on the internals

    // The order being matched. It is not in the book while it trades.
    struct Taker {
        std::uint32_t clientId;
        std::uint32_t clientOrderId;
        std::uint32_t limitIndex; // worst level it may trade at
        Quantity remaining;
    };

    // --- commands ---

    void onNew(OrderBook& book, const Command& c) noexcept {
        if (const RejectReason why = validateNew(book, c); why != RejectReason::None)
            return reject(c, why);
        if (c.side == Side::Buy)
            executeNew<Side::Buy>(book, c);
        else
            executeNew<Side::Sell>(book, c);
    }

    // The order of these checks decides which reason a client sees, so it is
    // part of the behaviour. The reference book must use the same order.
    [[nodiscard]] RejectReason validateNew(const OrderBook& book, const Command& c) const noexcept {
        if (!isValid(c.side)) return RejectReason::InvalidSide;
        if (!isValid(c.orderType)) return RejectReason::InvalidOrderType;
        if (!isValid(c.timeInForce)) return RejectReason::InvalidTimeInForce;
        if ((c.flags & ~kFlagPostOnly) != 0) return RejectReason::InvalidFlags;
        if (c.quantity == 0) return RejectReason::InvalidQuantity;
        const bool gtc = c.timeInForce == TimeInForce::GTC;
        const bool limit = c.orderType == OrderType::Limit;
        if (!limit && gtc) return RejectReason::MarketGtc;
        if ((c.flags & kFlagPostOnly) != 0 && !(limit && gtc))
            return RejectReason::PostOnlyNotAllowed;
        if (limit && !book.inRange(c.price)) return RejectReason::PriceOutOfRange;
        if (lookup(makeKey(c.clientId, c.clientOrderId)) != kNullOrder)
            return RejectReason::DuplicateOrderId;
        // Checked before matching: a rejected order must not have traded, and
        // whether a remainder will need the slot is not known yet.
        if (gtc && pool_.freeCount() == 0) return RejectReason::BookFull;
        return RejectReason::None;
    }

    template <Side S> void executeNew(OrderBook& book, const Command& c) noexcept {
        constexpr Side kOther = opposite(S);
        const bool limit = c.orderType == OrderType::Limit;
        Taker taker{c.clientId, c.clientOrderId,
                    limit ? book.indexOf(c.price) : worstIndex<S>(book), c.quantity};

        if ((c.flags & kFlagPostOnly) != 0 && crosses<S>(book.template best<kOther>(), taker))
            return reject(c, RejectReason::PostOnlyWouldTrade);

        emitOrder(EventType::Accepted, book, S, 0, c.clientId, c.clientOrderId, limit ? c.price : 0,
                  c.quantity, c.quantity);

        if (c.timeInForce == TimeInForce::FOK && !canFill<S>(book, taker)) {
            emitOrder(EventType::Cancelled, book, S, raw(CancelReason::FokNotFillable), c.clientId,
                      c.clientOrderId, limit ? c.price : 0, c.quantity, 0);
            return;
        }

        match<S>(book, taker);
        if (taker.remaining == 0) return;

        if (c.timeInForce != TimeInForce::GTC) {
            emitOrder(EventType::Cancelled, book, S, raw(CancelReason::IocRemainder), c.clientId,
                      c.clientOrderId, limit ? c.price : 0, taker.remaining, 0);
            return;
        }

        const OrderIndex index = pool_.allocate(); // validateNew saw a free slot
        Order& order = pool_[index];
        order.key = makeKey(c.clientId, c.clientOrderId);
        order.level = taker.limitIndex;
        order.remaining = taker.remaining;
        order.filled = c.quantity - taker.remaining;
        order.bookIndex = bookIndex(book);
        order.side = S;
        order.flags = c.flags;
        orders_.insert(order.key, index);
        book.pushBack(pool_, index);
        emitLevel(book, S, taker.limitIndex);
    }

    void onCancel(OrderBook& book, const Command& c) noexcept {
        const OrderIndex index = findOrder(book, c);
        if (index == kNullOrder) return reject(c, RejectReason::UnknownOrder);
        cancelResting(book, index, CancelReason::Requested);
    }

    void onModify(OrderBook& book, const Command& c) noexcept {
        if (c.quantity == 0) return reject(c, RejectReason::InvalidQuantity);
        if (!book.inRange(c.price)) return reject(c, RejectReason::PriceOutOfRange);
        const OrderIndex index = findOrder(book, c);
        if (index == kNullOrder) return reject(c, RejectReason::UnknownOrder);

        Order& order = pool_[index];
        if (c.quantity <= order.filled)
            return cancelResting(book, index, CancelReason::ModifiedToFilled);

        const Quantity remaining = c.quantity - order.filled;
        if (book.indexOf(c.price) == order.level && remaining <= order.remaining) {
            // Keeps its place in the queue.
            const Quantity reduction = order.remaining - remaining;
            order.remaining = remaining;
            const std::uint32_t level = order.level;
            book.level(order.side, level).quantity -= reduction;
            emitOrder(EventType::Modified, book, order.side, 0, c.clientId, c.clientOrderId,
                      c.price, c.quantity, remaining);
            if (reduction != 0) emitLevel(book, order.side, level);
            return;
        }
        if (order.side == Side::Buy)
            requeue<Side::Buy>(book, index, c, remaining);
        else
            requeue<Side::Sell>(book, index, c, remaining);
    }

    // A modify that loses priority: behaves like a new order that remembers
    // what it already filled. It keeps its pool slot and map entry.
    template <Side S>
    void requeue(OrderBook& book, OrderIndex index, const Command& c, Quantity remaining) noexcept {
        Order& order = pool_[index];
        Taker taker{c.clientId, c.clientOrderId, book.indexOf(c.price), remaining};
        if ((order.flags & kFlagPostOnly) != 0 &&
            crosses<S>(book.template best<opposite(S)>(), taker))
            return reject(c, RejectReason::PostOnlyWouldTrade);

        const std::uint32_t oldLevel = order.level;
        book.remove(pool_, index);
        emitOrder(EventType::Modified, book, S, 0, c.clientId, c.clientOrderId, c.price, c.quantity,
                  remaining);
        emitLevel(book, S, oldLevel);

        match<S>(book, taker);
        if (taker.remaining == 0) {
            release(index);
            return;
        }
        order.level = taker.limitIndex;
        order.remaining = taker.remaining;
        order.filled = c.quantity - taker.remaining;
        book.pushBack(pool_, index);
        emitLevel(book, S, taker.limitIndex);
    }

    // --- matching ---

    template <Side S> static std::uint32_t worstIndex(const OrderBook& book) noexcept {
        return S == Side::Buy ? book.indexOf(book.config().maxPrice) : 0;
    }

    template <Side S> static bool crosses(std::uint32_t oppositeBest, const Taker& taker) noexcept {
        if (oppositeBest == OrderBook::npos) return false;
        return S == Side::Buy ? oppositeBest <= taker.limitIndex : oppositeBest >= taker.limitIndex;
    }

    template <Side S> static bool canFill(const OrderBook& book, const Taker& taker) noexcept {
        constexpr Side kOther = opposite(S);
        LevelQuantity available = 0;
        for (std::uint32_t i = book.template best<kOther>(); crosses<S>(i, taker);
             i = book.template worse<kOther>(i)) {
            available += book.level(kOther, i).quantity;
            if (available >= taker.remaining) return true;
        }
        return false;
    }

    template <Side S> void match(OrderBook& book, Taker& taker) noexcept {
        constexpr Side kOther = opposite(S);
        while (taker.remaining > 0) {
            const std::uint32_t index = book.template best<kOther>();
            if (!crosses<S>(index, taker)) return;
            Level& level = book.level(kOther, index);
            const Price price = book.priceOf(index);
            do {
                const OrderIndex makerIndex = level.head;
                Order& maker = pool_[makerIndex];
                const Quantity fill = std::min(taker.remaining, maker.remaining);
                taker.remaining -= fill;
                maker.remaining -= fill;
                maker.filled += fill;
                level.quantity -= fill;
                emitTrade(book, S, price, fill, taker, maker);
                if (maker.remaining == 0) {
                    book.remove(pool_, makerIndex);
                    release(makerIndex);
                }
            } while (taker.remaining > 0 && level.count > 0);
            emitLevel(book, kOther, index);
        }
    }

    // --- helpers ---

    [[nodiscard]] OrderBook* findBook(std::uint32_t symbolId) noexcept {
        // A handful of symbols, so a scan beats a hash.
        for (OrderBook& book : books_)
            if (book.config().id == symbolId) return &book;
        return nullptr;
    }
    [[nodiscard]] std::uint16_t bookIndex(const OrderBook& book) const noexcept {
        return static_cast<std::uint16_t>(&book - books_.data());
    }
    [[nodiscard]] OrderIndex findOrder(const OrderBook& book, const Command& c) const noexcept {
        const OrderIndex index = lookup(makeKey(c.clientId, c.clientOrderId));
        if (index != kNullOrder && pool_[index].bookIndex != bookIndex(book)) return kNullOrder;
        return index;
    }

    [[nodiscard]] OrderIndex lookup(OrderKey key) const noexcept {
        return orders_.find(key, [this](OrderIndex index) { return pool_[index].key; });
    }

    void release(OrderIndex index) noexcept {
        orders_.erase(pool_[index].key, index);
        pool_.release(index);
    }

    void cancelResting(OrderBook& book, OrderIndex index, CancelReason why) noexcept {
        const Order& order = pool_[index];
        const Side side = order.side;
        const std::uint32_t level = order.level;
        book.remove(pool_, index);
        emitOrder(EventType::Cancelled, book, side, raw(why), keyClient(order.key),
                  keyOrder(order.key), book.priceOf(level), order.remaining, 0);
        release(index);
        emitLevel(book, side, level);
    }

    template <Side S, typename Visitor>
    void visitSide(const OrderBook& book, Visitor& visit) const {
        for (std::uint32_t i = book.template best<S>(); i != OrderBook::npos;
             i = book.template worse<S>(i))
            for (OrderIndex o = book.level(S, i).head; o != kNullOrder; o = pool_[o].next) {
                const Order& order = pool_[o];
                visit(book.config().id, S, book.priceOf(i), keyClient(order.key),
                      keyOrder(order.key), order.remaining, order.filled);
            }
    }

    // --- events ---

    template <typename Reason> static std::uint8_t raw(Reason r) noexcept {
        return static_cast<std::uint8_t>(r);
    }

    Event makeEvent(EventType type, std::uint32_t symbolId, Side side,
                    std::uint8_t reason) noexcept {
        Event e{};
        e.commandSequence = commandSequence_;
        e.eventSequence = ++eventSequence_;
        e.symbolId = symbolId;
        e.type = type;
        e.side = side;
        e.reason = reason;
        return e;
    }

    void emitOrder(EventType type, const OrderBook& book, Side side, std::uint8_t reason,
                   std::uint32_t clientId, std::uint32_t clientOrderId, Price price,
                   Quantity quantity, Quantity remaining) noexcept {
        Event e = makeEvent(type, book.config().id, side, reason);
        e.order = OrderInfo{clientId, clientOrderId, price, quantity, remaining, {}};
        sink_.onEvent(e);
    }

    // Echoes the command as sent, even its invalid parts.
    void reject(const Command& c, RejectReason why) noexcept {
        Event e = makeEvent(EventType::Rejected, c.symbolId, c.side, raw(why));
        e.order = OrderInfo{c.clientId, c.clientOrderId, c.price, c.quantity, 0, {}};
        sink_.onEvent(e);
    }

    void emitTrade(const OrderBook& book, Side takerSide, Price price, Quantity quantity,
                   const Taker& taker, const Order& maker) noexcept {
        Event e = makeEvent(EventType::Trade, book.config().id, takerSide, 0);
        e.trade = TradeInfo{price,
                            quantity,
                            taker.clientId,
                            taker.clientOrderId,
                            taker.remaining,
                            keyClient(maker.key),
                            keyOrder(maker.key),
                            maker.remaining,
                            {}};
        sink_.onEvent(e);
    }

    void emitLevel(const OrderBook& book, Side side, std::uint32_t index) noexcept {
        const Level& level = book.level(side, index);
        Event e = makeEvent(EventType::LevelUpdate, book.config().id, side, 0);
        e.level = LevelInfo{book.priceOf(index), level.quantity, level.count, {}};
        sink_.onEvent(e);
    }

    // At most once per command, and only if the touch changed.
    void publishTop(OrderBook& book) noexcept {
        TopInfo top{};
        if (const std::uint32_t bid = book.best<Side::Buy>(); bid != OrderBook::npos) {
            top.bidPrice = book.priceOf(bid);
            top.bidQuantity = book.level(Side::Buy, bid).quantity;
        }
        if (const std::uint32_t ask = book.best<Side::Sell>(); ask != OrderBook::npos) {
            top.askPrice = book.priceOf(ask);
            top.askQuantity = book.level(Side::Sell, ask).quantity;
        }
        const TopInfo& last = book.lastTop;
        if (top.bidPrice == last.bidPrice && top.bidQuantity == last.bidQuantity &&
            top.askPrice == last.askPrice && top.askQuantity == last.askQuantity)
            return;
        book.lastTop = top;
        Event e = makeEvent(EventType::TopOfBook, book.config().id, Side::Buy, 0);
        e.top = top;
        sink_.onEvent(e);
    }

    Sink& sink_;
    OrderPool pool_;
    OrderMap orders_;
    std::vector<OrderBook> books_;
    std::uint64_t commandSequence_ = 0;
    std::uint64_t eventSequence_ = 0;
};

} // namespace me
