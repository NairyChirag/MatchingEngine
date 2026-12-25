// Prints a journal's config, its records and the state of its tail.
#include <cstdio>
#include <exception>

#include "runtime/journal.h"
#include "tools/args.h"

int main(int argc, char** argv) {
    const me::Args args(argc, argv);
    const std::string path = args.positional();
    if (path.empty()) {
        std::fputs("usage: journal_inspect [--from=N] [--limit=N] JOURNAL\n", stderr);
        return 2;
    }
    const std::uint64_t from = args.number("--from", 1);
    const std::uint64_t limit = args.number("--limit", 20);
    try {
        const auto show = [&](const me::Command& c) {
            if (c.sequence < from || c.sequence - from >= limit) return;
            constexpr const char* kTypes[] = {"?", "NEW", "CANCEL", "MODIFY"};
            const auto type = static_cast<unsigned>(c.type);
            std::printf("%10llu %-6s client=%u order=%u symbol=%u",
                        static_cast<unsigned long long>(c.sequence), kTypes[type <= 3 ? type : 0],
                        c.clientId, c.clientOrderId, c.symbolId);
            if (c.type != me::CommandType::Cancel)
                std::printf(" price=%lld quantity=%u", static_cast<long long>(c.price), c.quantity);
            if (c.type == me::CommandType::NewOrder)
                std::printf(" side=%u type=%u tif=%u flags=%u", static_cast<unsigned>(c.side),
                            static_cast<unsigned>(c.orderType),
                            static_cast<unsigned>(c.timeInForce), c.flags);
            std::printf("\n");
        };
        const me::JournalScan scan =
            me::scanJournal(path, show, [](const me::EngineConfig& config) {
                std::printf("capacity=%u\n", config.orderCapacity);
                for (const auto& s : config.symbols)
                    std::printf("symbol=%u prices=%lld..%lld\n", s.id,
                                static_cast<long long>(s.minPrice),
                                static_cast<long long>(s.maxPrice));
            });
        std::printf("%llu intact records, %llu damaged bytes at the end\n",
                    static_cast<unsigned long long>(scan.records),
                    static_cast<unsigned long long>(scan.tornBytes));
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
