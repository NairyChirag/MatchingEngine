// Wires the four threads together. Also usable inside a test process.
#pragma once

#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

#include "core/matching_engine.h"
#include "runtime/journal.h"
#include "server/gateway.h"
#include "server/market_data_cache.h"
#include "server/publisher.h"
#include "server/server_config.h"
#include "server/shared.h"

namespace me {

// Sends events to the publisher's ring, or, while the journal is replayed
// before the threads start, straight into the market data cache.
class RingSink {
public:
    RingSink(Shared& shared, MarketDataCache& cache, IdleMode idle)
        : shared_(shared), cache_(cache), idle_(idle) {}

    void onEvent(const Event& e) noexcept {
        if (recovering_) return cache_.apply(e);
        while (!shared_.toPublisher.tryPush(e)) {
            // The publisher never blocks on a client, so space will come.
            if (shared_.failed.load(std::memory_order_relaxed)) return;
            idle_.wait();
        }
    }
    void goLive() noexcept { recovering_ = false; }

private:
    Shared& shared_;
    MarketDataCache& cache_;
    Idle idle_;
    bool recovering_ = true;
};

class Server {
public:
    // Recovers from the journal and starts listening. Throws on failure.
    explicit Server(ServerConfig config);
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    void start();
    void requestStop() noexcept { shared_.stop.store(true, std::memory_order_relaxed); }
    // Waits for all threads. Returns false if the journal failed.
    bool join();

    [[nodiscard]] bool failed() const noexcept {
        return shared_.failed.load(std::memory_order_relaxed);
    }
    [[nodiscard]] std::uint16_t port() const noexcept { return gateway_->port(); }
    [[nodiscard]] std::uint64_t recoveredCommands() const noexcept { return recovered_; }
    [[nodiscard]] std::uint64_t truncatedBytes() const noexcept {
        return journal_->truncatedBytes();
    }
    // Only while no thread is running.
    [[nodiscard]] const MatchingEngine<RingSink>& engine() const noexcept { return engine_; }

private:
    void runMatching();
    void runJournal();

    ServerConfig config_;
    Shared shared_;
    MarketDataCache cache_;
    RingSink sink_;
    MatchingEngine<RingSink> engine_;
    std::unique_ptr<JournalWriter> journal_;
    std::unique_ptr<Gateway> gateway_;
    Publisher publisher_;
    std::uint64_t recovered_ = 0;
    std::vector<std::thread> threads_;
};

} // namespace me
