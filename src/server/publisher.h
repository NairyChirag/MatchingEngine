// Turns engine events into messages and sends them. Never waits for a client:
// each has a bounded backlog, and one that exceeds it is disconnected.
#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "protocol/codec.h"
#include "server/market_data_cache.h"
#include "server/server_config.h"
#include "server/shared.h"

namespace me {

class Publisher {
public:
    Publisher(const ServerConfig& config, Shared& shared, MarketDataCache& cache)
        : config_(config), shared_(shared), cache_(cache), idle_(config.idle) {}

    void run();

private:
    struct Session {
        SessionId id = 0;
        int fd = -1;
        std::uint32_t clientId = 0;
        bool marketData = false;
        bool queued = false;    // already in dirty_
        std::uint32_t sent = 0; // messages, for the outbound header
        std::vector<std::byte> backlog;
        std::size_t start = 0; // bytes of backlog already sent
    };

    void drainControl();
    void open(const SessionControl& message);
    void rejectLogin(const SessionControl& message);
    void dispatch(const Event& e);
    template <typename Message> void toClient(std::uint32_t clientId, Message message);
    template <typename Message> void toSubscribers(const Message& message);
    // Returns false if the session overflowed and is gone.
    template <typename Message> bool append(Session& session, Message message);
    void flushDirty();
    // Returns false if the connection is broken.
    static bool flush(Session& session);
    void release(SessionId id);

    const ServerConfig& config_;
    Shared& shared_;
    MarketDataCache& cache_;
    Idle idle_;
    std::unordered_map<SessionId, Session> sessions_;
    std::unordered_map<std::uint32_t, SessionId> byClient_;
    std::vector<SessionId> subscribers_;
    std::vector<SessionId> dirty_; // sessions with unsent bytes
    std::vector<SessionId> stillDirty_;
    std::uint64_t durable_ = 0;
};

} // namespace me
