// Replays a journal and prints a hash of every output event and of the final
// book. With --engine=both it also checks the fast book against the reference.
#include <cstdio>
#include <exception>
#include <memory>

#include "core/matching_engine.h"
#include "ref/reference_engine.h"
#include "runtime/journal.h"
#include "tools/args.h"
#include "tools/book_hash.h"

namespace {

struct Result {
    std::uint64_t commands = 0;
    std::uint64_t events = 0;
    std::uint64_t eventHash = 0;
    std::uint64_t bookHash = 0;
    std::uint32_t resting = 0;
    std::uint64_t tornBytes = 0;
    bool operator==(const Result&) const = default;
};

template <template <typename> class Engine> Result replay(const std::string& path) {
    me::HashSink sink;
    std::unique_ptr<Engine<me::HashSink>> engine;
    const me::JournalScan scan = me::scanJournal(
        path, [&](const me::Command& c) { engine->onCommand(c); },
        [&](const me::EngineConfig& config) {
            engine = std::make_unique<Engine<me::HashSink>>(config, sink);
        });
    return {scan.records,
            sink.events,
            sink.hash.value(),
            me::hashBook(*engine),
            engine->restingOrders(),
            scan.tornBytes};
}

void print(const char* name, const Result& r) {
    std::printf("engine=%s commands=%llu events=%llu resting=%u torn=%llu output=%016llx "
                "book=%016llx\n",
                name, static_cast<unsigned long long>(r.commands),
                static_cast<unsigned long long>(r.events), r.resting,
                static_cast<unsigned long long>(r.tornBytes),
                static_cast<unsigned long long>(r.eventHash),
                static_cast<unsigned long long>(r.bookHash));
}

} // namespace

int main(int argc, char** argv) {
    const me::Args args(argc, argv);
    const std::string path = args.positional();
    const std::string engine = args.text("--engine", "fast");
    if (path.empty() || (engine != "fast" && engine != "ref" && engine != "both")) {
        std::fputs("usage: replay [--engine=fast|ref|both] JOURNAL\n", stderr);
        return 2;
    }
    try {
        Result fast;
        Result reference;
        if (engine != "ref") print("fast", fast = replay<me::MatchingEngine>(path));
        if (engine != "fast") print("ref", reference = replay<me::ref::ReferenceEngine>(path));
        if (engine == "both" && !(fast == reference)) {
            std::fputs("MISMATCH between the fast and reference engines\n", stderr);
            return 1;
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
