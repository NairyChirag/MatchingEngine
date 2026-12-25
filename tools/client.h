// Minimal blocking client for tools and tests.
#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "protocol/codec.h"

namespace me {

// One received message, still in wire form.
struct Received {
    protocol::Header header{};
    std::byte bytes[protocol::kMaxOutbound]{};
    template <typename Message> [[nodiscard]] Message as() const noexcept {
        return protocol::read<Message>(std::span<const std::byte>(bytes));
    }
};

class Client {
public:
    Client(const std::string& host, std::uint16_t port, int receiveBufferBytes = 0) {
        fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd_ < 0) throw std::system_error(errno, std::generic_category(), "socket");
        if (receiveBufferBytes > 0)
            ::setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &receiveBufferBytes,
                         sizeof receiveBufferBytes);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        if (::inet_pton(AF_INET, host.c_str(), &address.sin_addr) != 1 ||
            ::connect(fd_, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
            const int error = errno;
            ::close(fd_);
            throw std::system_error(error, std::generic_category(), "connect");
        }
        const int on = 1;
        ::setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    }
    Client(Client&& other) noexcept
        : fd_(std::exchange(other.fd_, -1)), input_(std::move(other.input_)), start_(other.start_) {
    }
    Client& operator=(Client&&) = delete;
    ~Client() {
        if (fd_ >= 0) ::close(fd_);
    }

    [[nodiscard]] int fd() const noexcept { return fd_; }

    // Returns false if the connection is broken.
    bool sendBytes(std::span<const std::byte> bytes) noexcept {
        while (!bytes.empty()) {
            const ssize_t n = ::send(fd_, bytes.data(), bytes.size(), MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            bytes = bytes.subspan(static_cast<std::size_t>(n));
        }
        return true;
    }
    template <typename Message> bool send(const Message& message) noexcept {
        return sendBytes(std::as_bytes(std::span(&message, 1)));
    }

    bool login(std::uint32_t clientId, std::uint32_t flags = 0) noexcept {
        auto m = protocol::make<protocol::Login>(protocol::MessageType::Login);
        m.clientId = clientId;
        m.flags = flags;
        return send(m);
    }

    // Next message, or nothing on timeout or a closed connection.
    std::optional<Received> receive(int timeoutMs) {
        for (;;) {
            if (auto message = parse()) return message;
            pollfd p{fd_, POLLIN, 0};
            if (::poll(&p, 1, timeoutMs) <= 0) return std::nullopt;
            if (!fill(0)) return std::nullopt;
        }
    }

    // For busy polling: reads whatever is there, then parse() until empty.
    bool fill(int flags) {
        input_.erase(input_.begin(), input_.begin() + static_cast<std::ptrdiff_t>(start_));
        start_ = 0;
        const std::size_t used = input_.size();
        input_.resize(used + kReadBytes);
        const ssize_t n = ::recv(fd_, input_.data() + used, kReadBytes, flags);
        input_.resize(used + (n > 0 ? static_cast<std::size_t>(n) : 0));
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return true;
        if (n <= 0) closed_ = true;
        return n > 0;
    }
    std::optional<Received> parse() {
        const auto rest = std::span<const std::byte>(input_).subspan(start_);
        if (rest.size() < sizeof(protocol::Header)) return std::nullopt;
        Received out;
        out.header = protocol::read<protocol::Header>(rest);
        const std::size_t length = out.header.length;
        if (length < sizeof(protocol::Header) || length > sizeof out.bytes) {
            closed_ = true; // not something the server sends
            return std::nullopt;
        }
        if (rest.size() < length) return std::nullopt;
        std::memcpy(out.bytes, rest.data(), length);
        start_ += length;
        return out;
    }
    [[nodiscard]] bool closed() const noexcept { return closed_; }

private:
    static constexpr std::size_t kReadBytes = std::size_t{64} * 1024;
    int fd_ = -1;
    std::vector<std::byte> input_;
    std::size_t start_ = 0;
    bool closed_ = false;
};

} // namespace me
