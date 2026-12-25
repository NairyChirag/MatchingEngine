#include "server/publisher.h"

#include <sys/socket.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace me {
namespace {

// Events handled between flushes: enough to share a send call between many
// messages, few enough not to delay the first.
constexpr std::size_t kBatch = 256;

} // namespace

void Publisher::run() {
    for (;;) {
        // Read the flags before the ring: if the producer had finished by now,
        // an empty ring really is the end.
        const bool upstreamDone = shared_.matchingDone.load(std::memory_order_acquire) &&
                                  shared_.journalDone.load(std::memory_order_acquire);
        if (shared_.failed.load(std::memory_order_acquire)) break;

        const std::size_t available = std::min(shared_.toPublisher.readable(), kBatch);
        // Must come after readable(). Its acquire makes visible everything that
        // led to those events, including the session openings before them.
        drainControl();

        std::size_t done = 0;
        for (; done < available; ++done) {
            const Event& e = shared_.toPublisher.peek(done);
            if (config_.durability == Durability::Sync && e.commandSequence > durable_) {
                durable_ = shared_.durableSequence.load(std::memory_order_acquire);
                if (e.commandSequence > durable_) break; // not on disk yet
            }
            dispatch(e);
        }
        shared_.toPublisher.consume(done);
        flushDirty();

        if (done > 0) {
            idle_.reset();
        } else {
            if (upstreamDone && available == 0) break;
            idle_.wait();
        }
    }
}

void Publisher::drainControl() {
    SessionControl message;
    while (shared_.control.tryPop(message)) {
        switch (message.kind) {
        case SessionControl::Kind::Open: open(message); break;
        case SessionControl::Kind::RejectLogin: rejectLogin(message); break;
        // Ignored if we released it first; the gateway gets exactly one answer.
        case SessionControl::Kind::Close: release(message.session); break;
        }
    }
}

void Publisher::open(const SessionControl& message) {
    Session& session = sessions_[message.session];
    session.id = message.session;
    session.fd = message.fd;
    session.clientId = message.clientId;
    session.marketData = (message.loginFlags & protocol::kLoginMarketData) != 0;
    byClient_[message.clientId] = message.session;

    auto accepted = protocol::make<protocol::LoginAccepted>(protocol::MessageType::LoginAccepted);
    accepted.clientId = message.clientId;
    if (!append(session, accepted) || !session.marketData) return;

    subscribers_.push_back(session.id);
    bool alive = true;
    cache_.snapshot([&](const Event& e) {
        if (!alive) return; // released: `session` no longer exists
        alive = e.type == EventType::TopOfBook ? append(session, protocol::encodeTop(e))
                                               : append(session, protocol::encodeLevel(e));
    });
}

void Publisher::rejectLogin(const SessionControl& message) {
    auto m = protocol::make<protocol::OrderUpdate>(protocol::MessageType::Rejected);
    m.detail = static_cast<std::uint8_t>(RejectReason::ClientAlreadyConnected);
    // Best effort, and the first bytes on this socket, so they will fit.
    (void)::send(message.fd, &m, sizeof m, MSG_DONTWAIT | MSG_NOSIGNAL);
    (void)shared_.released.tryPush(message.session);
}

void Publisher::dispatch(const Event& e) {
    cache_.apply(e);
    switch (e.type) {
    case EventType::Trade:
        toClient(e.trade.makerClientId, protocol::encodeTrade(e, protocol::TradeRole::Maker));
        toClient(e.trade.takerClientId, protocol::encodeTrade(e, protocol::TradeRole::Taker));
        toSubscribers(protocol::encodeTrade(e, protocol::TradeRole::Public));
        break;
    case EventType::LevelUpdate: toSubscribers(protocol::encodeLevel(e)); break;
    case EventType::TopOfBook: toSubscribers(protocol::encodeTop(e)); break;
    default: toClient(e.order.clientId, protocol::encodeOrder(e)); break;
    }
}

template <typename Message> void Publisher::toClient(std::uint32_t clientId, Message message) {
    const auto it = byClient_.find(clientId);
    if (it == byClient_.end()) return; // not connected; its orders live on
    append(sessions_.at(it->second), message);
}

template <typename Message> void Publisher::toSubscribers(const Message& message) {
    // append may remove the current entry, so only step past survivors.
    for (std::size_t i = 0; i < subscribers_.size();)
        if (append(sessions_.at(subscribers_[i]), message)) ++i;
}

template <typename Message> bool Publisher::append(Session& session, Message message) {
    if (session.backlog.size() - session.start + sizeof message > config_.maxClientBacklog) {
        release(session.id);
        return false;
    }
    message.header.sequence = ++session.sent;
    const std::size_t at = session.backlog.size();
    session.backlog.resize(at + sizeof message);
    std::memcpy(session.backlog.data() + at, &message, sizeof message);
    if (!session.queued) {
        session.queued = true;
        dirty_.push_back(session.id);
    }
    return true;
}

void Publisher::flushDirty() {
    stillDirty_.clear();
    for (std::size_t i = 0; i < dirty_.size(); ++i) {
        const auto it = sessions_.find(dirty_[i]);
        if (it == sessions_.end()) continue;
        if (!flush(it->second))
            release(it->first);
        else if (it->second.queued)
            stillDirty_.push_back(it->first);
    }
    dirty_.swap(stillDirty_);
}

bool Publisher::flush(Session& session) {
    while (session.start < session.backlog.size()) {
        const ssize_t n =
            ::send(session.fd, session.backlog.data() + session.start,
                   session.backlog.size() - session.start, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN) return false;
            // Slow client: keep the rest for later. Drop the sent part once it
            // is the bigger half, so moving bytes stays cheap on average.
            if (session.start > session.backlog.size() / 2) {
                session.backlog.erase(session.backlog.begin(),
                                      session.backlog.begin() +
                                          static_cast<std::ptrdiff_t>(session.start));
                session.start = 0;
            }
            return true;
        }
        session.start += static_cast<std::size_t>(n);
    }
    session.backlog.clear(); // keeps its capacity
    session.start = 0;
    session.queued = false;
    return true;
}

void Publisher::release(SessionId id) {
    const auto it = sessions_.find(id);
    if (it == sessions_.end()) return;
    if (it->second.marketData) std::erase(subscribers_, id);
    byClient_.erase(it->second.clientId);
    // Wakes the peer now. Closing the descriptor is the gateway's job.
    ::shutdown(it->second.fd, SHUT_RDWR);
    sessions_.erase(it);
    (void)shared_.released.tryPush(id);
}

} // namespace me
