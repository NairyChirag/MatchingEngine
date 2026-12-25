// Seeded, realistic order flow. Prices cluster around a mid that drifts, and
// cancels name orders that are really resting, which the generator knows
// because it runs the commands through an engine of its own as it goes.
#pragma once

#include <algorithm>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "core/matching_engine.h"
#include "core/random.h"

namespace me {

struct FlowConfig {
    std::uint64_t seed = 1;
    std::uint32_t prefill = 20000; // passive orders before the mix starts
    std::uint32_t commands = 1000000;
    std::uint32_t passivePercent = 45;
    std::uint32_t cancelPercent = 45; // the rest cross the spread
    Price maxPrice = 99999;           // the range is 0..maxPrice
    std::uint32_t meanDistance = 20;  // of passive orders from the mid, in ticks
    std::uint32_t tickStep = 1;       // passive prices are multiples of this
    Quantity crossMultiplier = 1;     // aggressive size, relative to the default
    std::uint32_t clients = 16;
};

struct Flow {
    EngineConfig engine;
    std::vector<Command> prefill;
    std::vector<Command> commands;
};

namespace detail {

// Keeps the set of resting ids and the touch up to date from events.
class FlowTracker {
public:
    void onEvent(const Event& e) noexcept {
        switch (e.type) {
        case EventType::Trade:
            if (e.trade.makerRemaining == 0)
                remove(makeKey(e.trade.makerClientId, e.trade.makerOrderId));
            break;
        case EventType::Cancelled: remove(makeKey(e.order.clientId, e.order.clientOrderId)); break;
        case EventType::TopOfBook: top = e.top; break;
        default: break;
        }
    }
    void add(OrderKey key) {
        where_[key] = keys_.size();
        keys_.push_back(key);
    }
    [[nodiscard]] std::size_t size() const { return keys_.size(); }
    [[nodiscard]] OrderKey at(std::size_t i) const { return keys_[i]; }
    TopInfo top{};

private:
    void remove(OrderKey key) {
        const auto it = where_.find(key);
        if (it == where_.end()) return; // an aggressive order; never tracked
        const std::size_t hole = it->second;
        where_.erase(it);
        if (hole + 1 != keys_.size()) {
            keys_[hole] = keys_.back();
            where_[keys_[hole]] = hole;
        }
        keys_.pop_back();
    }
    std::vector<OrderKey> keys_;
    std::unordered_map<OrderKey, std::size_t> where_;
};

} // namespace detail

inline Flow generateFlow(const FlowConfig& f) {
    Flow flow;
    flow.engine.symbols = {{1, 0, f.maxPrice}};
    flow.engine.orderCapacity = std::max<std::uint32_t>(1U << 16, f.prefill * 4);
    flow.engine.hashSeed = 1;

    detail::FlowTracker live;
    const auto engine = std::make_unique<MatchingEngine<detail::FlowTracker>>(flow.engine, live);
    Random random(f.seed);
    Price mid = f.maxPrice / 2;
    std::uint32_t nextId = 1;
    std::uint64_t sequence = 0;

    const auto run = [&](std::vector<Command>& out, Command c) {
        c.sequence = ++sequence;
        engine->onCommand(c);
        out.push_back(c);
    };
    const auto newOrder = [&](Side side, Price price, Quantity quantity) {
        Command c;
        c.clientId = 1 + nextId % f.clients;
        c.clientOrderId = nextId++;
        c.symbolId = 1;
        c.side = side;
        c.price = std::clamp<Price>(price, 0, f.maxPrice);
        c.quantity = quantity;
        return c;
    };
    const auto passive = [&](std::vector<Command>& out) {
        const Side side = random.chance(50) ? Side::Buy : Side::Sell;
        // The smaller of two draws makes near prices more common than far ones.
        const std::uint64_t spread = 4ULL * f.meanDistance;
        const auto distance =
            1 + static_cast<Price>(std::min(random.below(spread), random.below(spread)));
        const auto step = static_cast<Price>(f.tickStep);
        Price price = side == Side::Buy ? mid - distance * step : mid + distance * step;
        // Never cross, so that the share of aggressive orders stays as asked.
        if (side == Side::Buy && live.top.askQuantity > 0)
            price = std::min(price, live.top.askPrice - 1);
        if (side == Side::Sell && live.top.bidQuantity > 0)
            price = std::max(price, live.top.bidPrice + 1);
        const Command c = newOrder(side, price, static_cast<Quantity>(1 + random.below(100)));
        const std::uint32_t before = engine->restingOrders();
        run(out, c);
        if (engine->restingOrders() > before) live.add(makeKey(c.clientId, c.clientOrderId));
    };

    flow.prefill.reserve(f.prefill);
    for (std::uint32_t i = 0; i < f.prefill; ++i) passive(flow.prefill);
    flow.commands.reserve(f.commands);
    for (std::uint32_t i = 0; i < f.commands; ++i) {
        if (i % 64 == 0)
            mid = std::clamp<Price>(mid + random.between(-1, 1) * static_cast<Price>(f.tickStep),
                                    f.maxPrice / 4, f.maxPrice / 4 * 3);
        const std::uint64_t kind = random.below(100);
        if (kind < f.passivePercent) {
            passive(flow.commands);
        } else if (kind < f.passivePercent + f.cancelPercent) {
            if (live.size() < f.prefill / 2 + 1) { // keep the book from emptying
                passive(flow.commands);
                continue;
            }
            const OrderKey key = live.at(random.below(live.size()));
            Command c;
            c.type = CommandType::Cancel;
            c.clientId = keyClient(key);
            c.clientOrderId = keyOrder(key);
            c.symbolId = 1;
            run(flow.commands, c);
        } else {
            const Side side = random.chance(50) ? Side::Buy : Side::Sell;
            Command c =
                newOrder(side, 0, static_cast<Quantity>(1 + random.below(20)) * f.crossMultiplier);
            c.price = side == Side::Buy ? f.maxPrice : 0;
            c.timeInForce = TimeInForce::IOC;
            run(flow.commands, c);
        }
    }
    return flow;
}

} // namespace me
