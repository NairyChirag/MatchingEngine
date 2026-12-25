// Pure functions between bytes and messages. No sockets, no state.
#pragma once

#include <cstddef>
#include <cstring>
#include <span>

#include "core/types.h"
#include "protocol/messages.h"

namespace me::protocol {

// memcpy is the only defined way to turn received bytes into a struct; a
// reinterpret_cast would break aliasing and alignment rules. Compilers turn
// this into plain loads.
template <typename Message> Message read(std::span<const std::byte> bytes) noexcept {
    Message m;
    std::memcpy(&m, bytes.data(), sizeof m);
    return m;
}

enum class DecodeStatus : std::uint8_t { NeedMore, Ok, Malformed };

struct Decoded {
    DecodeStatus status = DecodeStatus::NeedMore;
    std::size_t consumed = 0;
    bool isLogin = false;
    std::uint32_t loginClientId = 0;
    std::uint32_t loginFlags = 0;
    // clientId, sequence and timestamp are left for the gateway to fill in.
    Command command{};
};

constexpr std::size_t inboundSize(MessageType type) noexcept {
    switch (type) {
    case MessageType::NewOrder: return sizeof(NewOrder);
    case MessageType::CancelOrder: return sizeof(CancelOrder);
    case MessageType::ModifyOrder: return sizeof(ModifyOrder);
    case MessageType::Login: return sizeof(Login);
    default: return 0; // unknown, or a type only the server sends
    }
}

// Decodes the first message in `bytes`. The header is judged as soon as it is
// complete, so a bad length cannot make the server wait for more data.
// Malformed is about framing; bad field values are left to the engine, which
// answers them with a sequenced rejection.
inline Decoded decode(std::span<const std::byte> bytes) noexcept {
    Decoded out;
    if (bytes.size() < sizeof(Header)) return out;
    const auto header = read<Header>(bytes);
    const std::size_t size = inboundSize(header.type);
    if (header.version != kVersion || size == 0 || header.length != size) {
        out.status = DecodeStatus::Malformed;
        return out;
    }
    if (bytes.size() < size) return out;

    out.status = DecodeStatus::Ok;
    out.consumed = size;
    Command& c = out.command;
    switch (header.type) {
    case MessageType::NewOrder: {
        const auto m = read<NewOrder>(bytes);
        c.type = CommandType::NewOrder;
        c.clientOrderId = m.clientOrderId;
        c.symbolId = m.symbolId;
        c.price = m.price;
        c.quantity = m.quantity;
        // Defined for any byte, because these enums have a fixed underlying type.
        c.side = static_cast<Side>(m.side);
        c.orderType = static_cast<OrderType>(m.orderType);
        c.timeInForce = static_cast<TimeInForce>(m.timeInForce);
        c.flags = m.flags;
        break;
    }
    case MessageType::CancelOrder: {
        const auto m = read<CancelOrder>(bytes);
        c.type = CommandType::Cancel;
        c.clientOrderId = m.clientOrderId;
        c.symbolId = m.symbolId;
        break;
    }
    case MessageType::ModifyOrder: {
        const auto m = read<ModifyOrder>(bytes);
        if (m.padding != 0) out.status = DecodeStatus::Malformed;
        c.type = CommandType::Modify;
        c.clientOrderId = m.clientOrderId;
        c.symbolId = m.symbolId;
        c.price = m.price;
        c.quantity = m.quantity;
        break;
    }
    default: { // Login: inboundSize accepted the type
        const auto m = read<Login>(bytes);
        if ((m.flags & ~kLoginMarketData) != 0) out.status = DecodeStatus::Malformed;
        out.isLogin = true;
        out.loginClientId = m.clientId;
        out.loginFlags = m.flags;
        break;
    }
    }
    return out;
}

template <typename Message> Message make(MessageType type, std::uint32_t sequence = 0) noexcept {
    Message m{};
    m.header = Header{sizeof(Message), type, kVersion, sequence};
    return m;
}

// --- engine events to messages ---

inline MessageType messageType(EventType type) noexcept {
    switch (type) {
    case EventType::Accepted: return MessageType::Accepted;
    case EventType::Rejected: return MessageType::Rejected;
    case EventType::Trade: return MessageType::Trade;
    case EventType::Cancelled: return MessageType::Cancelled;
    case EventType::Modified: return MessageType::Modified;
    case EventType::TopOfBook: return MessageType::TopOfBook;
    default: return MessageType::LevelUpdate;
    }
}

inline OrderUpdate encodeOrder(const Event& e) noexcept {
    auto m = make<OrderUpdate>(messageType(e.type));
    m.commandSequence = e.commandSequence;
    m.eventSequence = e.eventSequence;
    m.price = e.order.price;
    m.clientOrderId = e.order.clientOrderId;
    m.symbolId = e.symbolId;
    m.quantity = e.order.quantity;
    m.remaining = e.order.remaining;
    m.side = static_cast<std::uint8_t>(e.side);
    m.detail = e.reason;
    return m;
}

// Each recipient sees its own order's id, side and remaining quantity. The
// public print has none of them, and its side is the taker's.
inline OrderUpdate encodeTrade(const Event& e, TradeRole role) noexcept {
    auto m = make<OrderUpdate>(MessageType::Trade);
    m.commandSequence = e.commandSequence;
    m.eventSequence = e.eventSequence;
    m.price = e.trade.price;
    m.symbolId = e.symbolId;
    m.quantity = e.trade.quantity;
    m.side = static_cast<std::uint8_t>(role == TradeRole::Maker ? opposite(e.side) : e.side);
    m.detail = static_cast<std::uint8_t>(role);
    if (role == TradeRole::Taker) {
        m.clientOrderId = e.trade.takerOrderId;
        m.remaining = e.trade.takerRemaining;
    } else if (role == TradeRole::Maker) {
        m.clientOrderId = e.trade.makerOrderId;
        m.remaining = e.trade.makerRemaining;
    }
    return m;
}

inline LevelUpdate encodeLevel(const Event& e) noexcept {
    auto m = make<LevelUpdate>(MessageType::LevelUpdate);
    m.commandSequence = e.commandSequence;
    m.eventSequence = e.eventSequence;
    m.price = e.level.price;
    m.quantity = e.level.quantity;
    m.symbolId = e.symbolId;
    m.orderCount = e.level.orderCount;
    m.side = static_cast<std::uint8_t>(e.side);
    return m;
}

inline TopOfBook encodeTop(const Event& e) noexcept {
    auto m = make<TopOfBook>(MessageType::TopOfBook);
    m.commandSequence = e.commandSequence;
    m.eventSequence = e.eventSequence;
    m.bidPrice = e.top.bidPrice;
    m.bidQuantity = e.top.bidQuantity;
    m.askPrice = e.top.askPrice;
    m.askQuantity = e.top.askQuantity;
    m.symbolId = e.symbolId;
    return m;
}

} // namespace me::protocol
