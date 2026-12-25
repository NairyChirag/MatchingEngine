#include "server/gateway.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <system_error>

#include "protocol/codec.h"

namespace me {
namespace {

// Bounds how long one busy client can hold the gateway before others get a turn.
constexpr std::size_t kReadBytes = std::size_t{64} * 1024;

[[noreturn]] void fail(const char* what) {
    throw std::system_error(errno, std::generic_category(), what);
}

} // namespace

Gateway::Gateway(const ServerConfig& config, Shared& shared, std::uint64_t lastSequence)
    : config_(config), shared_(shared), sequence_(lastSequence), idle_(config.idle) {
    listenFd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listenFd_ < 0) fail("socket");
    const int on = 1;
    ::setsockopt(listenFd_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(config.port);
    if (::inet_pton(AF_INET, config.bindAddress.c_str(), &address.sin_addr) != 1) {
        errno = EINVAL;
        fail("bind address");
    }
    if (::bind(listenFd_, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0)
        fail("bind");
    if (::listen(listenFd_, 128) != 0) fail("listen");
    socklen_t length = sizeof address;
    if (::getsockname(listenFd_, reinterpret_cast<sockaddr*>(&address), &length) != 0)
        fail("getsockname");
    port_ = ntohs(address.sin_port);

    epollFd_ = ::epoll_create1(EPOLL_CLOEXEC);
    if (epollFd_ < 0) fail("epoll_create1");
    epoll_event event{};
    event.events = EPOLLIN;
    event.data.u64 = 0;
    if (::epoll_ctl(epollFd_, EPOLL_CTL_ADD, listenFd_, &event) != 0) fail("epoll_ctl");
}

// Runs after every thread has been joined, so nobody else holds a socket.
Gateway::~Gateway() {
    for (const auto& [id, session] : sessions_) ::close(session->fd);
    if (epollFd_ >= 0) ::close(epollFd_);
    if (listenFd_ >= 0) ::close(listenFd_);
}

void Gateway::run() {
    // Busy polling keeps the thread on its core, so no wake-up delay is paid.
    const int timeoutMs = config_.idle == IdleMode::Spin ? 0 : 1;
    std::array<epoll_event, 64> events{};
    while (!shared_.stop.load(std::memory_order_relaxed) &&
           !shared_.failed.load(std::memory_order_relaxed)) {
        drainReleased();
        const int ready =
            ::epoll_wait(epollFd_, events.data(), static_cast<int>(events.size()), timeoutMs);
        for (int i = 0; i < ready; ++i) {
            const SessionId id = events[static_cast<std::size_t>(i)].data.u64;
            if (id == 0) {
                acceptAll();
                continue;
            }
            // Looked up by id: an earlier event in this batch may have ended it.
            if (const auto it = sessions_.find(id); it != sessions_.end()) onReadable(*it->second);
        }
        if (awaitingLogin_ > 0) expireLogins(nowNs());
    }
    shared_.gatewayDone.store(true, std::memory_order_release);
}

void Gateway::acceptAll() {
    for (;;) {
        const int fd = ::accept4(listenFd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) return; // nothing left, or an error that concerns one connection
        if (sessions_.size() >= config_.maxSessions) {
            ::close(fd);
            continue;
        }
        const int on = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
        if (config_.sendBufferBytes > 0)
            ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &config_.sendBufferBytes,
                         sizeof config_.sendBufferBytes);
        auto session = std::make_unique<Session>();
        session->id = nextSession_++;
        session->fd = fd;
        session->acceptedNs = nowNs();
        session->input.resize(kReadBytes);
        epoll_event event{};
        event.events = EPOLLIN;
        event.data.u64 = session->id;
        if (::epoll_ctl(epollFd_, EPOLL_CTL_ADD, fd, &event) != 0) {
            ::close(fd);
            continue;
        }
        ++awaitingLogin_;
        sessions_.emplace(session->id, std::move(session));
    }
}

void Gateway::onReadable(Session& session) {
    if (session.state == State::Closing) return;
    const ssize_t n = ::recv(session.fd, session.input.data() + session.used,
                             session.input.size() - session.used, 0);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) return disconnect(session);
    session.used += static_cast<std::size_t>(n);
    // One clock read per batch. The engine never reads a clock itself.
    decodeAll(session, nowNs());
}

bool Gateway::decodeAll(Session& session, std::uint64_t receivedNs) {
    std::size_t at = 0;
    for (;;) {
        const auto decoded =
            protocol::decode(std::span(session.input).first(session.used).subspan(at));
        if (decoded.status == protocol::DecodeStatus::NeedMore) break;
        const bool loggedIn = session.state == State::Active;
        // Malformed bytes, a command before login, or a second login.
        if (decoded.status == protocol::DecodeStatus::Malformed || decoded.isLogin == loggedIn) {
            disconnect(session);
            return false;
        }
        if (decoded.isLogin) {
            if (!login(session, decoded.loginClientId, decoded.loginFlags)) return false;
        } else {
            Command command = decoded.command;
            command.clientId = session.clientId;
            command.timestampNs = receivedNs;
            if (!forward(command)) return false; // shutting down
        }
        at += decoded.consumed;
    }
    // Keep the partial message. It is shorter than one message, so the buffer
    // always has room for more.
    session.used -= at;
    std::memmove(session.input.data(), session.input.data() + at, session.used);
    return true;
}

bool Gateway::login(Session& session, std::uint32_t clientId, std::uint32_t flags) {
    --awaitingLogin_;
    session.clientId = clientId;
    SessionControl message{session.id, SessionControl::Kind::Open, session.fd, clientId, flags};
    if (!connectedClients_.insert(clientId).second) {
        // Only the publisher writes to sockets, so it sends the refusal too.
        message.kind = SessionControl::Kind::RejectLogin;
        ::epoll_ctl(epollFd_, EPOLL_CTL_DEL, session.fd, nullptr);
        session.state = State::Closing;
        sendControl(message);
        return false;
    }
    session.hasClientId = true;
    session.state = State::Active;
    // Pushed before any of this client's commands, so the publisher learns of
    // the session before it sees an event for it.
    sendControl(message);
    return true;
}

bool Gateway::forward(Command command) {
    // Both rings must have room before either is written, or matching and the
    // journal could disagree. While we wait here no socket is read, the kernel
    // buffers fill up and TCP slows the clients down.
    while (!shared_.toMatching.hasSpace() || !shared_.toJournal.hasSpace()) {
        if (shared_.failed.load(std::memory_order_relaxed)) return false;
        idle_.wait();
    }
    idle_.reset();
    command.sequence = ++sequence_;
    (void)shared_.toJournal.tryPush(command);
    (void)shared_.toMatching.tryPush(command);
    return true;
}

void Gateway::disconnect(Session& session) {
    ::epoll_ctl(epollFd_, EPOLL_CTL_DEL, session.fd, nullptr);
    if (session.state == State::AwaitingLogin) {
        --awaitingLogin_;
        ::close(session.fd);
        sessions_.erase(session.id);
        return;
    }
    // The publisher may be writing to this socket right now. If we closed it,
    // the number could be reused by a new connection under its feet.
    session.state = State::Closing;
    sendControl({session.id, SessionControl::Kind::Close, session.fd, session.clientId, 0});
}

void Gateway::drainReleased() {
    SessionId id = 0;
    while (shared_.released.tryPop(id)) {
        const auto it = sessions_.find(id);
        if (it == sessions_.end()) continue;
        const Session& session = *it->second;
        if (session.hasClientId) connectedClients_.erase(session.clientId);
        ::close(session.fd); // also removes it from epoll
        sessions_.erase(it);
    }
}

void Gateway::expireLogins(std::uint64_t now) {
    const std::uint64_t limit = static_cast<std::uint64_t>(config_.loginTimeoutMs) * 1'000'000;
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        Session& session = *(it++)->second; // disconnect may erase it
        if (session.state == State::AwaitingLogin && now - session.acceptedNs > limit)
            disconnect(session);
    }
}

void Gateway::sendControl(const SessionControl& message) {
    // Sized so that this succeeds; see Shared::control.
    while (!shared_.control.tryPush(message)) {
        if (shared_.failed.load(std::memory_order_relaxed)) return;
        idle_.wait();
    }
}

} // namespace me
