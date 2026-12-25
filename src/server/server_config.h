#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "core/config.h"
#include "runtime/thread_util.h"

namespace me {

enum class Durability : std::uint8_t {
    Async, // publish at once; a crash can lose commands clients saw answered
    Sync   // publish only what is on disk
};

struct ServerConfig {
    EngineConfig engine;
    std::string journalPath = "engine.journal";
    std::string bindAddress = "127.0.0.1"; // there is no authentication
    std::uint16_t port = 0;                // 0 picks a free one
    Durability durability = Durability::Async;
    IdleMode idle = IdleMode::Yield;
    // CPU for each thread, or -1 to let the scheduler choose.
    int gatewayCpu = -1;
    int matchingCpu = -1;
    int journalCpu = -1;
    int publisherCpu = -1;
    std::size_t ringCapacity = 1U << 16;
    std::size_t maxSessions = 1024;
    std::size_t maxClientBacklog = 4U << 20; // bytes a client may lag behind
    std::uint32_t loginTimeoutMs = 5000;
    std::uint32_t asyncSyncIntervalMs = 10; // how often async mode calls fdatasync
    int sendBufferBytes = 0;                // SO_SNDBUF, or 0 for the default
};

} // namespace me
