// The publisher's own copy of every level, so a new subscriber can be sent the
// whole book without touching the matching thread.
#pragma once

#include <cstdint>
#include <vector>

#include "core/config.h"
#include "core/types.h"

namespace me {

class MarketDataCache {
public:
    explicit MarketDataCache(const EngineConfig& config) {
        for (const SymbolConfig& s : config.symbols) {
            const auto levels = static_cast<std::size_t>(s.maxPrice - s.minPrice + 1);
            symbols_.push_back({s, {std::vector<Cell>(levels), std::vector<Cell>(levels)}, {}});
        }
    }

    void apply(const Event& e) noexcept {
        if (e.type != EventType::LevelUpdate && e.type != EventType::TopOfBook) return;
        for (Symbol& s : symbols_) {
            if (s.config.id != e.symbolId) continue;
            if (e.type == EventType::TopOfBook)
                s.top = e.top;
            else
                s.sides[static_cast<std::size_t>(e.side)][static_cast<std::size_t>(
                    e.level.price - s.config.minPrice)] = {e.level.quantity, e.level.orderCount};
            break;
        }
        commandSequence_ = e.commandSequence;
        eventSequence_ = e.eventSequence;
    }

    // The current book as LevelUpdate and TopOfBook events. They carry the
    // sequence of the last update applied.
    template <typename Visitor> void snapshot(Visitor&& visit) const {
        for (const Symbol& s : symbols_) {
            for (const Side side : {Side::Buy, Side::Sell}) {
                const auto& cells = s.sides[static_cast<std::size_t>(side)];
                for (std::size_t i = 0; i < cells.size(); ++i) {
                    if (cells[i].quantity == 0) continue;
                    Event e = event(EventType::LevelUpdate, s.config.id, side);
                    e.level.price = s.config.minPrice + static_cast<Price>(i);
                    e.level.quantity = cells[i].quantity;
                    e.level.orderCount = cells[i].count;
                    visit(e);
                }
            }
            Event e = event(EventType::TopOfBook, s.config.id, Side::Buy);
            e.top = s.top;
            visit(e);
        }
    }

private:
    struct Cell {
        LevelQuantity quantity = 0;
        std::uint32_t count = 0;
    };
    struct Symbol {
        SymbolConfig config;
        std::vector<Cell> sides[2];
        TopInfo top;
    };

    [[nodiscard]] Event event(EventType type, std::uint32_t symbolId, Side side) const noexcept {
        Event e{};
        e.commandSequence = commandSequence_;
        e.eventSequence = eventSequence_;
        e.type = type;
        e.symbolId = symbolId;
        e.side = side;
        return e;
    }

    std::vector<Symbol> symbols_;
    std::uint64_t commandSequence_ = 0;
    std::uint64_t eventSequence_ = 0;
};

} // namespace me
