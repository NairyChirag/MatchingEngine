// Writes a journal of realistic flow, or with --random of hostile commands, for
// replay checks without a server.
#include <cstdio>
#include <exception>
#include <vector>

#include "runtime/journal.h"
#include "tools/args.h"
#include "tools/flow.h"
#include "tools/random_commands.h"

int main(int argc, char** argv) {
    const me::Args args(argc, argv);
    const std::string path = args.positional();
    if (path.empty()) {
        std::fputs("usage: genjournal [--seed=N] [--commands=N] [--prefill=N] [--random] JOURNAL\n",
                   stderr);
        return 2;
    }
    try {
        me::FlowConfig config;
        config.seed = args.number("--seed", 1);
        config.commands = static_cast<std::uint32_t>(args.number("--commands", 100000));
        config.prefill = static_cast<std::uint32_t>(args.number("--prefill", 1000));
        me::Flow flow;
        if (args.flag("--random")) {
            const me::Profile p{"", {{{1, 0, 40}, {2, -20, 20}}, 64, 0}, -2, 42, 4, 40, 50, 20, 20,
                                5};
            me::Random random(config.seed);
            flow.engine = p.config;
            for (std::uint32_t i = 1; i <= config.commands; ++i) {
                flow.commands.push_back(me::randomCommand(random, p));
                flow.commands.back().sequence = i;
            }
        } else {
            flow = me::generateFlow(config);
        }
        me::JournalWriter journal(path, flow.engine, {});
        if (journal.lastSequence() != 0) {
            std::fputs("error: the journal already has records\n", stderr);
            return 1;
        }
        std::vector<me::JournalRecord> records;
        for (const auto* part : {&flow.prefill, &flow.commands})
            for (const me::Command& c : *part) records.push_back(me::makeRecord(c));
        if (!journal.append(records) || !journal.sync()) {
            std::perror("write");
            return 1;
        }
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
