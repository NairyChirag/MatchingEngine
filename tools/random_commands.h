// Random commands for differential testing: hostile rather than realistic.
#pragma once

#include <cstdint>
#include <ostream>

#include "core/config.h"
#include "core/random.h"
#include "core/types.h"

namespace me {

// What random commands look like. Small ranges make collisions, crossings and
// id reuse common.
struct Profile {
    const char* name;
    EngineConfig config;
    Price low;
    Price high;
    std::uint32_t clients;
    std::uint32_t ids;
    Quantity maxQuantity;
    std::uint32_t cancelPercent;
    std::uint32_t modifyPercent;
    std::uint32_t garbagePercent; // commands with an invalid field
};

// Without this GoogleTest names parameters by dumping their bytes.
inline void PrintTo(const Profile& p, std::ostream* out) { *out << p.name; }

inline Command randomCommand(Random& random, const Profile& p) {
    Command c;
    c.clientId = static_cast<std::uint32_t>(random.below(p.clients));
    c.clientOrderId = static_cast<std::uint32_t>(random.below(p.ids));
    c.symbolId = p.config.symbols[random.below(p.config.symbols.size())].id;
    c.side = static_cast<Side>(random.below(2));
    c.price = random.between(p.low, p.high);
    c.quantity = static_cast<Quantity>(1 + random.below(p.maxQuantity));
    const std::uint64_t kind = random.below(100);
    if (kind < p.cancelPercent) {
        c.type = CommandType::Cancel;
    } else if (kind < p.cancelPercent + p.modifyPercent) {
        c.type = CommandType::Modify;
    } else {
        const std::uint64_t shape = random.below(100);
        if (shape < 60) {
            if (random.chance(20)) c.flags = kFlagPostOnly;
        } else if (shape < 75) {
            c.timeInForce = TimeInForce::IOC;
        } else if (shape < 90) {
            c.timeInForce = TimeInForce::FOK;
        } else {
            c.orderType = OrderType::Market;
            c.timeInForce = random.chance(50) ? TimeInForce::IOC : TimeInForce::FOK;
        }
    }
    if (random.chance(p.garbagePercent)) {
        const auto byte = static_cast<std::uint8_t>(random.next());
        switch (random.below(9)) {
        case 0: c.type = static_cast<CommandType>(byte); break;
        case 1: c.side = static_cast<Side>(byte); break;
        case 2: c.orderType = static_cast<OrderType>(byte); break;
        case 3: c.timeInForce = static_cast<TimeInForce>(byte); break;
        case 4: c.flags = byte; break;
        case 5: c.quantity = random.chance(50) ? 0 : UINT32_MAX; break;
        case 6: c.price = static_cast<Price>(random.next()); break;
        case 7: c.symbolId = byte; break;
        default: c.flags = kFlagPostOnly; break;
        }
    }
    return c;
}

} // namespace me
