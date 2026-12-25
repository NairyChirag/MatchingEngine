// The order flows every benchmark uses. Same seed, same commands.
#pragma once

#include <array>

#include "tools/flow.h"

namespace me {

struct Scenario {
    const char* name;
    FlowConfig flow;
};

inline std::array<Scenario, 4> scenarios() {
    FlowConfig standard;
    FlowConfig deep;
    deep.prefill = 500000;
    FlowConfig sparse; // few orders, levels hundreds of ticks apart
    sparse.prefill = 500;
    sparse.maxPrice = 999999;
    sparse.tickStep = 499;
    FlowConfig sweep; // each aggressive order eats through many levels
    sweep.crossMultiplier = 400;
    sweep.passivePercent = 95; // the sweeps empty the book, so nothing is cancelled
    sweep.cancelPercent = 0;
    return {{{"default", standard}, {"deep", deep}, {"sparse", sparse}, {"sweep", sweep}}};
}

struct CountSink {
    std::uint64_t events = 0;
    std::uint64_t trades = 0;
    void onEvent(const Event& e) noexcept {
        ++events;
        trades += e.type == EventType::Trade;
    }
};

} // namespace me
