// Hardware counters per command, read around the measured loop only. `perf
// stat` on a whole benchmark would also count building the flow and the book.
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "bench/scenarios.h"
#include "core/matching_engine.h"
#include "ref/reference_engine.h"
#include "runtime/thread_util.h"
#include "tools/args.h"

namespace {

constexpr std::uint64_t cacheEvent(std::uint64_t cache) {
    return cache | (PERF_COUNT_HW_CACHE_OP_READ << 8) | (PERF_COUNT_HW_CACHE_RESULT_MISS << 16);
}

struct Counter {
    const char* name;
    std::uint32_t type;
    std::uint64_t config;
};
constexpr std::array<Counter, 6> kCounters{{
    {"cycles", PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES},
    {"instr", PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS},
    {"br-miss", PERF_TYPE_HARDWARE, PERF_COUNT_HW_BRANCH_MISSES},
    {"L1d-miss", PERF_TYPE_HW_CACHE, cacheEvent(PERF_COUNT_HW_CACHE_L1D)},
    {"L2-miss", PERF_TYPE_HARDWARE, PERF_COUNT_HW_CACHE_MISSES},
    {"dTLB-miss", PERF_TYPE_HW_CACHE, cacheEvent(PERF_COUNT_HW_CACHE_DTLB)},
}};

class Counters {
public:
    Counters() {
        for (std::size_t i = 0; i < kCounters.size(); ++i) {
            perf_event_attr attr{};
            attr.size = sizeof attr;
            attr.type = kCounters[i].type;
            attr.config = kCounters[i].config;
            attr.disabled = i == 0;
            attr.exclude_kernel = 1;
            attr.exclude_hv = 1;
            fds_[i] = static_cast<int>(
                ::syscall(SYS_perf_event_open, &attr, 0, -1, i == 0 ? -1 : fds_[0], 0));
        }
    }
    ~Counters() {
        for (const int fd : fds_)
            if (fd >= 0) ::close(fd);
    }
    Counters(const Counters&) = delete;
    Counters& operator=(const Counters&) = delete;

    void start() const {
        ::ioctl(fds_[0], PERF_EVENT_IOC_RESET, PERF_IOC_FLAG_GROUP);
        ::ioctl(fds_[0], PERF_EVENT_IOC_ENABLE, PERF_IOC_FLAG_GROUP);
    }
    // -1 for a counter this machine does not offer.
    std::array<double, kCounters.size()> stop() const {
        ::ioctl(fds_[0], PERF_EVENT_IOC_DISABLE, PERF_IOC_FLAG_GROUP);
        std::array<double, kCounters.size()> out{};
        for (std::size_t i = 0; i < fds_.size(); ++i) {
            std::uint64_t v = 0;
            out[i] = fds_[i] >= 0 && ::read(fds_[i], &v, sizeof v) == sizeof v
                         ? static_cast<double>(v)
                         : -1;
        }
        return out;
    }

private:
    std::array<int, kCounters.size()> fds_{};
};

template <template <typename> class Engine>
void measure(const char* name, const me::Scenario& scenario, const me::Flow& flow, int runs,
             bool prefetch = false) {
    const Counters counters;
    std::vector<double> ns;
    std::array<double, kCounters.size()> best{};
    for (int run = 0; run < runs; ++run) {
        me::CountSink sink;
        const auto engine = std::make_unique<Engine<me::CountSink>>(flow.engine, sink);
        for (const me::Command& c : flow.prefill) engine->onCommand(c);
        counters.start();
        const std::uint64_t start = me::nowNs();
        if constexpr (requires { engine->prefetchSlot(flow.commands[0]); }) {
            const std::size_t count = flow.commands.size();
            for (std::size_t i = 0; i < count; ++i) {
                if (prefetch && i + engine->kPrefetchSlot < count) {
                    engine->prefetchSlot(flow.commands[i + engine->kPrefetchSlot]);
                    engine->prefetchOrder(flow.commands[i + engine->kPrefetchOrder]);
                }
                engine->onCommand(flow.commands[i]);
            }
        } else {
            for (const me::Command& c : flow.commands) engine->onCommand(c);
        }
        const auto elapsed = static_cast<double>(me::nowNs() - start);
        const auto values = counters.stop();
        const auto n = static_cast<double>(flow.commands.size());
        // Interference only ever adds time, so the fastest run is the cleanest.
        if (ns.empty() || elapsed / n < *std::min_element(ns.begin(), ns.end())) best = values;
        ns.push_back(elapsed / n);
    }
    std::sort(ns.begin(), ns.end());
    std::printf("%-9s %-8s ns/cmd min=%6.1f median=%6.1f max=%6.1f |", name, scenario.name,
                ns.front(), ns[ns.size() / 2], ns.back());
    for (std::size_t i = 0; i < best.size(); ++i)
        std::printf(" %s=%.2f", kCounters[i].name,
                    best[i] < 0 ? -1 : best[i] / static_cast<double>(flow.commands.size()));
    std::printf("\n");
}

} // namespace

int main(int argc, char** argv) {
    const me::Args args(argc, argv);
    const std::string only = args.text("--scenario", "");
    const int runs = static_cast<int>(args.number("--runs", 15));
    if (const auto cpu = args.number("--cpu", 1000); cpu < 1000)
        me::pinThisThread(static_cast<int>(cpu));
    for (const me::Scenario& s : me::scenarios()) {
        if (!only.empty() && only != s.name) continue;
        const me::Flow flow = me::generateFlow(s.flow);
        measure<me::MatchingEngine>("fast", s, flow, runs);
        if (args.flag("--prefetch")) measure<me::MatchingEngine>("prefetch", s, flow, runs, true);
        if (args.flag("--reference")) measure<me::ref::ReferenceEngine>("reference", s, flow, runs);
    }
    return 0;
}
