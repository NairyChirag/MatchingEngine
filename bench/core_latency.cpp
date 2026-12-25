// Latency of each command in the core, by command type, from the CPU's time
// stamp counter. Reading the counter takes time as well: that cost is measured
// the same way and printed, and it is not subtracted.
#include <x86intrin.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>

#include <hdr/hdr_histogram.h>

#include "bench/scenarios.h"
#include "core/matching_engine.h"
#include "ref/reference_engine.h"
#include "runtime/thread_util.h"
#include "tools/args.h"

namespace {

// lfence stops the timed work from leaking out past either read.
inline std::uint64_t ticksBefore() {
    _mm_lfence();
    const std::uint64_t t = __rdtsc();
    _mm_lfence();
    return t;
}
inline std::uint64_t ticksAfter() {
    unsigned cpu = 0;
    const std::uint64_t t = __rdtscp(&cpu); // waits for the timed work to finish
    _mm_lfence();
    return t;
}

double nsPerTick() {
    const std::uint64_t startNs = me::nowNs();
    const std::uint64_t start = __rdtsc();
    while (me::nowNs() - startNs < 200'000'000) {
    }
    const std::uint64_t ticks = __rdtsc() - start;
    return static_cast<double>(me::nowNs() - startNs) / static_cast<double>(ticks);
}

struct Histogram {
    Histogram() { hdr_init(1, 10'000'000'000, 3, &h); }
    ~Histogram() { hdr_close(h); }
    Histogram(const Histogram&) = delete;
    Histogram& operator=(const Histogram&) = delete;
    void add(std::uint64_t ticks) {
        hdr_record_value(h, static_cast<std::int64_t>(std::max<std::uint64_t>(ticks, 1)));
    }
    void print(const char* name, double scale) const {
        const auto at = [&](double p) {
            return static_cast<double>(hdr_value_at_percentile(h, p)) * scale;
        };
        std::printf("  %-10s p50=%6.0f p99=%6.0f p99.9=%7.0f max=%9.0f ns  n=%lld\n", name, at(50),
                    at(99), at(99.9), static_cast<double>(hdr_max(h)) * scale,
                    static_cast<long long>(h->total_count));
    }
    hdr_histogram* h = nullptr;
};

template <template <typename> class Engine>
void measure(const char* name, const me::Scenario& scenario, double scale) {
    const me::Flow flow = me::generateFlow(scenario.flow);
    me::CountSink sink;
    const auto engine = std::make_unique<Engine<me::CountSink>>(flow.engine, sink);
    for (const me::Command& c : flow.prefill) engine->onCommand(c);
    // The first tenth warms caches and branch predictors and is not recorded.
    const std::size_t warm = flow.commands.size() / 10;
    Histogram all;
    Histogram passive;
    Histogram cancel;
    Histogram cross;
    for (std::size_t i = 0; i < flow.commands.size(); ++i) {
        const me::Command& c = flow.commands[i];
        const std::uint64_t before = ticksBefore();
        engine->onCommand(c);
        const std::uint64_t ticks = ticksAfter() - before;
        if (i < warm) continue;
        all.add(ticks);
        if (c.type == me::CommandType::Cancel)
            cancel.add(ticks);
        else if (c.timeInForce == me::TimeInForce::GTC)
            passive.add(ticks);
        else
            cross.add(ticks);
    }
    std::printf("%s/%s\n", name, scenario.name);
    all.print("all", scale);
    passive.print("passive", scale);
    cancel.print("cancel", scale);
    cross.print("cross", scale);
}

} // namespace

int main(int argc, char** argv) {
    const me::Args args(argc, argv);
    const std::string only = args.text("--scenario", "");
    if (const auto cpu = args.number("--cpu", 1000); cpu < 1000)
        me::pinThisThread(static_cast<int>(cpu));
    const double scale = nsPerTick();
    Histogram overhead;
    for (int i = 0; i < 1'000'000; ++i) {
        const std::uint64_t before = ticksBefore();
        overhead.add(ticksAfter() - before);
    }
    std::printf("one tick = %.4f ns\ntimer overhead, included in every number below\n", scale);
    overhead.print("empty", scale);
    for (const me::Scenario& s : me::scenarios()) {
        if (!only.empty() && only != s.name) continue;
        measure<me::MatchingEngine>("fast", s, scale);
        if (args.flag("--reference")) measure<me::ref::ReferenceEngine>("reference", s, scale);
    }
    return 0;
}
