// Throughput of the core alone: one thread, commands already in memory.
#include <benchmark/benchmark.h>

#include <memory>

#include "bench/scenarios.h"
#include "core/matching_engine.h"
#include "ref/reference_engine.h"

namespace {

template <template <typename> class Engine>
void run(benchmark::State& state, const me::FlowConfig& config) {
    const me::Flow flow = me::generateFlow(config);
    me::CountSink sink;
    for (auto _ : state) {
        state.PauseTiming(); // building and filling the book is not measured
        sink = {};
        auto engine = std::make_unique<Engine<me::CountSink>>(flow.engine, sink);
        for (const me::Command& c : flow.prefill) engine->onCommand(c);
        sink = {};
        state.ResumeTiming();
        for (const me::Command& c : flow.commands) engine->onCommand(c);
        benchmark::DoNotOptimize(sink);
        state.PauseTiming();
        engine.reset();
        state.ResumeTiming();
    }
    const auto commands = static_cast<double>(flow.commands.size());
    state.SetItemsProcessed(static_cast<std::int64_t>(flow.commands.size()) * state.iterations());
    state.counters["events/cmd"] = static_cast<double>(sink.events) / commands;
    state.counters["trades/cmd"] = static_cast<double>(sink.trades) / commands;
}

} // namespace

int main(int argc, char** argv) {
    for (const me::Scenario& s : me::scenarios()) {
        const me::FlowConfig flow = s.flow;
        benchmark::RegisterBenchmark(
            (std::string("fast/") + s.name).c_str(),
            [flow](benchmark::State& b) { run<me::MatchingEngine>(b, flow); })
            ->Unit(benchmark::kMillisecond);
        benchmark::RegisterBenchmark(
            (std::string("reference/") + s.name).c_str(),
            [flow](benchmark::State& b) { run<me::ref::ReferenceEngine>(b, flow); })
            ->Unit(benchmark::kMillisecond);
    }
    benchmark::Initialize(&argc, argv);
    if (benchmark::ReportUnrecognizedArguments(argc, argv)) return 1;
    benchmark::RunSpecifiedBenchmarks();
    return 0;
}
