// Rebuilds every order's life from commands and events alone and checks the
// accounting the engine reports. It knows nothing about the engine's internals.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "core/types.h"

namespace me {

class Auditor {
public:
    // Events must be exactly those caused by `command`, in order.
    std::string onCommand(const Command& command, const std::vector<Event>& events) {
        if (events.empty()) return "command produced no events";
        tops_ = 0;
        for (std::size_t i = 0; i < events.size(); ++i) {
            const Event& e = events[i];
            if (e.commandSequence != command.sequence) return "wrong command sequence";
            if (e.eventSequence != ++eventSequence_) return "event sequence has a gap";
            if (std::string error = onEvent(command, e, i); !error.empty()) return error;
        }
        if (events[0].type == EventType::Rejected && events.size() != 1)
            return "a rejection must be the only event";
        return {};
    }

    [[nodiscard]] std::size_t openOrders() const { return open_.size(); }

private:
    struct Open {
        Side side;
        bool market;
        Price limit;
        std::uint64_t total;
        std::uint64_t filled = 0;
        [[nodiscard]] std::uint64_t remaining() const { return total - filled; }
    };

    std::string onEvent(const Command& c, const Event& e, std::size_t position) {
        switch (e.type) {
        case EventType::Accepted: {
            if (position != 0) return "Accepted is not first";
            const bool market = c.orderType == OrderType::Market;
            const auto [it, added] =
                open_.try_emplace(makeKey(e.order.clientId, e.order.clientOrderId),
                                  Open{e.side, market, e.order.price, e.order.quantity});
            if (!added) return "accepted a duplicate id";
            return e.order.remaining == e.order.quantity ? "" : "Accepted with a fill";
        }
        case EventType::Rejected: return position == 0 ? "" : "Rejected is not first";
        case EventType::Trade: {
            if (e.trade.quantity == 0) return "empty trade";
            std::string error = fill(makeKey(e.trade.takerClientId, e.trade.takerOrderId), e,
                                     e.trade.takerRemaining);
            if (error.empty())
                error = fill(makeKey(e.trade.makerClientId, e.trade.makerOrderId), e,
                             e.trade.makerRemaining);
            return error;
        }
        case EventType::Cancelled: {
            const auto it = open_.find(makeKey(e.order.clientId, e.order.clientOrderId));
            if (it == open_.end()) return "cancelled an order that is not open";
            // total = filled + cancelled + remaining, with nothing remaining.
            if (e.order.quantity != it->second.remaining() || e.order.remaining != 0)
                return "cancelled quantity does not add up";
            open_.erase(it);
            return {};
        }
        case EventType::Modified: {
            if (position != 0) return "Modified is not first";
            const auto it = open_.find(makeKey(e.order.clientId, e.order.clientOrderId));
            if (it == open_.end()) return "modified an order that is not open";
            it->second.total = e.order.quantity;
            it->second.limit = e.order.price;
            if (it->second.total <= it->second.filled) return "modified to nothing remaining";
            return e.order.remaining == it->second.remaining() ? "" : "Modified remaining is wrong";
        }
        case EventType::TopOfBook:
            if (++tops_ > 1) return "more than one TopOfBook";
            if (e.top.bidQuantity > 0 && e.top.askQuantity > 0 && e.top.bidPrice >= e.top.askPrice)
                return "published a crossed book";
            return {};
        case EventType::LevelUpdate:
            return (e.level.quantity == 0) == (e.level.orderCount == 0) ? ""
                                                                        : "quantity without orders";
        }
        return "unknown event type";
    }

    std::string fill(OrderKey key, const Event& e, Quantity reported) {
        const auto it = open_.find(key);
        if (it == open_.end()) return "traded an order that is not open";
        Open& o = it->second;
        if (!o.market) {
            const bool worse =
                o.side == Side::Buy ? e.trade.price > o.limit : e.trade.price < o.limit;
            if (worse) return "traded through a limit price";
        }
        if (e.trade.quantity > o.remaining()) return "overfilled";
        o.filled += e.trade.quantity;
        if (o.remaining() != reported) return "reported remaining is wrong";
        if (o.remaining() == 0) open_.erase(it);
        return {};
    }

    std::map<OrderKey, Open> open_;
    std::uint64_t eventSequence_ = 0;
    int tops_ = 0;
};

} // namespace me
