// Everything the four threads share. Each ring has one producer and one
// consumer, named in its comment.
#pragma once

#include <atomic>
#include <cstdint>

#include "core/types.h"
#include "runtime/spsc_ring.h"
#include "server/server_config.h"

namespace me {

using SessionId = std::uint64_t; // never reused, so a stale message is harmless

struct SessionControl {
    enum class Kind : std::uint8_t { Open, RejectLogin, Close };
    SessionId session = 0;
    Kind kind = Kind::Open;
    int fd = -1;
    std::uint32_t clientId = 0;
    std::uint32_t loginFlags = 0;
};

struct Shared {
    explicit Shared(const ServerConfig& config)
        : toMatching(config.ringCapacity), toJournal(config.ringCapacity),
          toPublisher(config.ringCapacity), control(config.maxSessions * 4),
          released(config.maxSessions * 2) {}

    SpscRing<Command> toMatching; // gateway -> matching
    SpscRing<Command> toJournal;  // gateway -> journal
    SpscRing<Event> toPublisher;  // matching -> publisher
    // gateway -> publisher. A session sends at most two messages here and its
    // slot is freed only after the publisher answers, so this cannot fill up.
    SpscRing<SessionControl> control;
    // publisher -> gateway: "I will not touch this session's socket again".
    SpscRing<SessionId> released;

    // Last command on disk. Written by the journal, read by the publisher.
    alignas(kCacheLine) std::atomic<std::uint64_t> durableSequence{0};

    alignas(kCacheLine) std::atomic<bool> stop{false}; // orderly shutdown requested
    std::atomic<bool> failed{false};                   // the journal is broken: everyone stops now
    // Set as each stage finishes, so the next one drains its ring and follows.
    std::atomic<bool> gatewayDone{false};
    std::atomic<bool> matchingDone{false};
    std::atomic<bool> journalDone{false};
};

} // namespace me
