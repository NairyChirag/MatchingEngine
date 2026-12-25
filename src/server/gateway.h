// Accepts connections, decodes messages and assigns command sequence numbers.
// Owns every socket: it alone closes them.
#pragma once

#include <cstddef>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "server/server_config.h"
#include "server/shared.h"

namespace me {

class Gateway {
public:
    // Binds and listens; throws std::system_error on failure.
    Gateway(const ServerConfig& config, Shared& shared, std::uint64_t lastSequence);
    ~Gateway();
    Gateway(const Gateway&) = delete;
    Gateway& operator=(const Gateway&) = delete;

    void run();
    [[nodiscard]] std::uint16_t port() const noexcept { return port_; }

private:
    enum class State : std::uint8_t {
        AwaitingLogin, // the publisher does not know this session
        Active,
        Closing // waiting for the publisher to let go of the socket
    };
    struct Session {
        SessionId id = 0;
        int fd = -1;
        State state = State::AwaitingLogin;
        bool hasClientId = false; // false for a session whose login was refused
        std::uint32_t clientId = 0;
        std::uint64_t acceptedNs = 0;
        std::size_t used = 0; // bytes in `input`
        std::vector<std::byte> input;
    };

    void acceptAll();
    void onReadable(Session& session);
    // Both return false when the session must not be touched any more.
    bool decodeAll(Session& session, std::uint64_t receivedNs);
    bool login(Session& session, std::uint32_t clientId, std::uint32_t flags);
    bool forward(Command command);
    void disconnect(Session& session);
    void drainReleased();
    void expireLogins(std::uint64_t now);
    void sendControl(const SessionControl& message);

    const ServerConfig& config_;
    Shared& shared_;
    int listenFd_ = -1;
    int epollFd_ = -1;
    std::uint16_t port_ = 0;
    std::uint64_t sequence_;
    SessionId nextSession_ = 1; // 0 marks the listener in epoll data
    std::unordered_map<SessionId, std::unique_ptr<Session>> sessions_;
    std::unordered_set<std::uint32_t> connectedClients_;
    std::size_t awaitingLogin_ = 0;
    Idle idle_;
};

} // namespace me
