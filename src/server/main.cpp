#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <random>
#include <string>
#include <string_view>
#include <thread>

#include "server/server.h"
#include "tools/book_hash.h"

namespace {

std::atomic<bool> stopRequested{false};
static_assert(std::atomic<bool>::is_always_lock_free, "used in a signal handler");
void onSignal(int) { stopRequested.store(true, std::memory_order_relaxed); }

constexpr const char* kUsage =
    "usage: me_server [options]\n"
    "  --port=N             TCP port (default 9001)\n"
    "  --bind=ADDRESS       default 127.0.0.1; there is NO authentication\n"
    "  --journal=PATH       default engine.journal\n"
    "  --durability=MODE    async (default) or sync\n"
    "  --symbol=ID:MIN:MAX  repeatable; default 1:0:99999\n"
    "  --capacity=N         maximum resting orders (default 1048576)\n"
    "  --spin               busy-wait on every thread: lowest latency, 4 full cores\n"
    "  --cpus=G,M,J,P       pin gateway, matching, journal and publisher\n";

bool parse(int argc, char** argv, me::ServerConfig& config) {
    config.port = 9001;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const auto value = [&](std::string_view name) -> const char* {
            return arg.starts_with(name) ? argv[i] + name.size() : nullptr;
        };
        if (const char* v = value("--port=")) {
            config.port = static_cast<std::uint16_t>(std::strtoul(v, nullptr, 10));
        } else if (const char* a = value("--bind=")) {
            config.bindAddress = a;
        } else if (const char* p = value("--journal=")) {
            config.journalPath = p;
        } else if (arg == "--durability=async") {
            config.durability = me::Durability::Async;
        } else if (arg == "--durability=sync") {
            config.durability = me::Durability::Sync;
        } else if (const char* s = value("--symbol=")) {
            unsigned id = 0;
            long long low = 0;
            long long high = 0;
            if (std::sscanf(s, "%u:%lld:%lld", &id, &low, &high) != 3) return false;
            config.engine.symbols.push_back({id, low, high});
        } else if (const char* c = value("--capacity=")) {
            config.engine.orderCapacity = static_cast<std::uint32_t>(std::strtoul(c, nullptr, 10));
        } else if (arg == "--spin") {
            config.idle = me::IdleMode::Spin;
        } else if (const char* cpus = value("--cpus=")) {
            if (std::sscanf(cpus, "%d,%d,%d,%d", &config.gatewayCpu, &config.matchingCpu,
                            &config.journalCpu, &config.publisherCpu) != 4)
                return false;
        } else {
            return false;
        }
    }
    if (config.engine.symbols.empty()) config.engine.symbols.push_back({1, 0, 99999});
    return true;
}

} // namespace

int main(int argc, char** argv) {
    me::ServerConfig config;
    if (!parse(argc, argv, config)) {
        std::fputs(kUsage, stderr);
        return 2;
    }
    config.engine.hashSeed =
        (static_cast<std::uint64_t>(std::random_device{}()) << 32) | std::random_device{}();
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
    std::signal(SIGXFSZ, SIG_IGN); // a file size limit should be a write error, not a kill
    try {
        me::Server server(config);
        if (server.truncatedBytes() > 0)
            std::printf("journal: cut off a torn tail of %llu bytes\n",
                        static_cast<unsigned long long>(server.truncatedBytes()));
        std::printf("recovered commands=%llu resting=%u book=%016llx\n",
                    static_cast<unsigned long long>(server.recoveredCommands()),
                    server.engine().restingOrders(),
                    static_cast<unsigned long long>(me::hashBook(server.engine())));
        server.start();
        std::printf("listening on %s:%u durability=%s\n", config.bindAddress.c_str(), server.port(),
                    config.durability == me::Durability::Sync ? "sync" : "async");
        std::fflush(stdout);
        while (!stopRequested.load(std::memory_order_relaxed) && !server.failed())
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        server.requestStop();
        return server.join() ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
