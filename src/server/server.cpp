#include "server/server.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace me {
namespace {

void prepareThread(const char* name, int cpu) {
    nameThisThread(name);
    if (cpu >= 0 && !pinThisThread(cpu))
        std::fprintf(stderr, "warning: could not pin %s to cpu %d\n", name, cpu);
}

} // namespace

Server::Server(ServerConfig config)
    : config_(std::move(config)), shared_(config_), cache_(config_.engine),
      sink_(shared_, cache_, config_.idle), engine_(config_.engine, sink_),
      publisher_(config_, shared_, cache_) {
    journal_ = std::make_unique<JournalWriter>(config_.journalPath, config_.engine,
                                               [this](const Command& c) { engine_.onCommand(c); });
    recovered_ = journal_->lastSequence();
    shared_.durableSequence.store(recovered_, std::memory_order_relaxed);
    sink_.goLive();
    gateway_ = std::make_unique<Gateway>(config_, shared_, recovered_);
}

Server::~Server() {
    requestStop();
    join();
}

void Server::start() {
    // Starting a thread synchronises with it, so everything recovered above is
    // visible to the new threads.
    threads_.emplace_back([this] {
        prepareThread("me-publisher", config_.publisherCpu);
        publisher_.run();
    });
    threads_.emplace_back([this] {
        prepareThread("me-journal", config_.journalCpu);
        runJournal();
    });
    threads_.emplace_back([this] {
        prepareThread("me-matching", config_.matchingCpu);
        runMatching();
    });
    threads_.emplace_back([this] {
        prepareThread("me-gateway", config_.gatewayCpu);
        gateway_->run();
    });
}

bool Server::join() {
    for (std::thread& t : threads_) t.join();
    threads_.clear();
    return !failed();
}

void Server::runMatching() {
    Idle idle(config_.idle);
    while (!shared_.failed.load(std::memory_order_relaxed)) {
        const bool upstreamDone = shared_.gatewayDone.load(std::memory_order_acquire);
        const std::size_t available = shared_.toMatching.readable();
        if (available == 0) {
            if (upstreamDone) break;
            idle.wait();
            continue;
        }
        idle.reset();
        for (std::size_t i = 0; i < available; ++i) {
            // With a backlog, start loading what the next commands will touch.
            const std::size_t waiting = available - i;
            if (waiting > engine_.kPrefetchSlot)
                engine_.prefetchSlot(shared_.toMatching.peek(engine_.kPrefetchSlot));
            if (waiting > engine_.kPrefetchOrder)
                engine_.prefetchOrder(shared_.toMatching.peek(engine_.kPrefetchOrder));
            engine_.onCommand(shared_.toMatching.peek());
            shared_.toMatching.consume(1);
        }
    }
    shared_.matchingDone.store(true, std::memory_order_release);
}

void Server::runJournal() {
    constexpr std::size_t kMaxBatch = 4096;
    std::vector<JournalRecord> batch(kMaxBatch);
    const std::uint64_t interval =
        config_.durability == Durability::Sync
            ? 0
            : static_cast<std::uint64_t>(config_.asyncSyncIntervalMs) * 1'000'000;
    std::uint64_t written = journal_->lastSequence();
    std::uint64_t synced = written;
    std::uint64_t lastSyncNs = nowNs();
    Idle idle(config_.idle);

    for (;;) {
        const bool upstreamDone = shared_.gatewayDone.load(std::memory_order_acquire);
        const std::size_t count = std::min(shared_.toJournal.readable(), kMaxBatch);
        for (std::size_t i = 0; i < count; ++i) batch[i] = makeRecord(shared_.toJournal.peek(i));
        shared_.toJournal.consume(count);
        bool ok = journal_->append(std::span(batch).first(count));
        if (count > 0) written = batch[count - 1].command.sequence;

        const bool finished = upstreamDone && count == 0;
        if (ok && written > synced && (finished || nowNs() - lastSyncNs >= interval)) {
            // Commands that arrive during the call form the next batch, so the
            // batch grows with load and the cost per command falls.
            ok = journal_->sync();
            lastSyncNs = nowNs();
            if (ok) {
                synced = written;
                shared_.durableSequence.store(synced, std::memory_order_release);
            }
        }
        if (!ok) {
            std::perror("journal write failed, stopping the engine");
            shared_.failed.store(true, std::memory_order_release);
            break;
        }
        if (finished) break;
        if (count == 0)
            idle.wait();
        else
            idle.reset();
    }
    shared_.journalDone.store(true, std::memory_order_release);
}

} // namespace me
