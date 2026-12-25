#include <gtest/gtest.h>

#include <cstdlib>
#include <iostream>

#include "support/differential.h"

namespace me {
namespace {

std::vector<Profile> profiles() {
    return {
        // name, config, low, high, clients, ids, maxQuantity, cancel%, modify%, garbage%
        {"tiny_book", {{{1, 1, 5}}, 16, 1}, 1, 5, 3, 12, 20, 20, 20, 5},
        {"pool_exhaustion", {{{1, -20, 20}}, 4, 2}, -20, 20, 4, 8, 5, 10, 15, 5},
        {"two_symbols", {{{1, 0, 100}, {9, -100, 0}}, 256, 3}, -20, 60, 4, 200, 100, 25, 15, 5},
        {"wide_sparse", {{{1, 0, 99999}}, 512, 4}, 0, 99999, 4, 400, 1000, 25, 20, 2},
        {"huge_quantities", {{{1, 0, 30}}, 64, 5}, 0, 30, 4, 40, UINT32_MAX, 20, 20, 5},
        {"deep_queue", {{{1, 0, 9}}, 4096, 6}, 0, 9, 8, 2000, 10, 30, 5, 1},
    };
}

std::uint64_t commandsPerProfile() {
    if (const char* text = std::getenv("ME_DIFF_COMMANDS")) return std::strtoull(text, nullptr, 10);
    return 200000;
}

class DifferentialTest : public ::testing::TestWithParam<Profile> {};

TEST_P(DifferentialTest, FastMatchesReference) {
    const Profile& p = GetParam();
    // The full check walks every level, so it is sampled on wide books.
    const std::size_t checkEvery = p.config.symbols[0].maxPrice > 1000 ? 20011 : 101;
    const std::uint64_t total = commandsPerProfile() / profiles().size() + 1;
    Differential<>::Runner runner(p.config);
    Random random(0xD1FF + p.config.hashSeed);
    std::uint64_t trades = 0;
    std::uint64_t rejects = 0;
    for (std::uint64_t i = 0; i < total; ++i) {
        const std::string error = runner.step(randomCommand(random, p), i % checkEvery == 0);
        if (error.empty()) {
            for (const Event& e : runner.lastEvents()) {
                trades += e.type == EventType::Trade;
                rejects += e.type == EventType::Rejected;
            }
            continue;
        }
        // Rebuild the input from the seed, shrink it and save it.
        Random again(0xD1FF + p.config.hashSeed);
        std::vector<Command> commands;
        for (std::uint64_t j = 0; j <= i; ++j) commands.push_back(randomCommand(again, p));
        const std::string report = describe(Differential<>(p.config, 1).shrink(commands));
        const std::string file = std::string("failure-") + p.name + ".txt";
        std::ofstream(file) << report;
        FAIL() << p.name << " command " << i << ": " << error << "\nminimal input, saved to "
               << file << ":\n"
               << report;
    }
    // Guards against a profile that silently stops exercising anything.
    EXPECT_GT(trades, total / 100);
    EXPECT_GT(rejects, 0U);
    std::cout << p.name << ": " << total << " commands, " << trades << " trades, " << rejects
              << " rejections, 0 differences\n";
}

INSTANTIATE_TEST_SUITE_P(Profiles, DifferentialTest, ::testing::ValuesIn(profiles()),
                         [](const auto& test) { return std::string(test.param.name); });

// --- the harness itself: a deliberately broken engine must be caught ---

template <typename Sink> struct Corrupting {
    Sink& sink;
    void onEvent(Event e) noexcept {
        // Off by one, but only on trades that leave the maker with exactly 3.
        if (e.type == EventType::Trade && e.trade.makerRemaining == 3) e.trade.quantity += 1;
        sink.onEvent(e);
    }
};

template <typename Sink> struct AdapterHolder {
    Corrupting<Sink> adapter;
};
// The holder is the first base so the adapter exists before the engine binds it.
template <typename Sink>
struct BrokenEngine : private AdapterHolder<Sink>, public MatchingEngine<Corrupting<Sink>> {
    BrokenEngine(const EngineConfig& config, Sink& sink)
        : AdapterHolder<Sink>{{sink}},
          MatchingEngine<Corrupting<Sink>>(config, AdapterHolder<Sink>::adapter) {}
};

TEST(DifferentialHarness, CatchesAndShrinksAnInjectedBug) {
    const Profile p = profiles()[0];
    Random random(1);
    std::vector<Command> commands;
    for (int i = 0; i < 3000; ++i) commands.push_back(randomCommand(random, p));
    const Differential<BrokenEngine> broken(p.config, 1);
    ASSERT_TRUE(broken.run(commands));
    const auto minimal = broken.shrink(commands);
    EXPECT_TRUE(broken.run(minimal));
    // One order to rest and one to hit it are enough to show this bug.
    EXPECT_EQ(minimal.size(), 2U) << describe(minimal);
    EXPECT_FALSE(Differential<>(p.config, 1).run(minimal));
}

} // namespace
} // namespace me
