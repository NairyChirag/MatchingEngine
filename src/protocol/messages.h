// Wire format, version 1. Little-endian, fixed-size, naturally aligned.
// docs/PROTOCOL.md describes the same layouts in prose.
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace me::protocol {

static_assert(std::endian::native == std::endian::little,
              "the codec copies structs as they are, so it needs a little-endian host");

inline constexpr std::uint8_t kVersion = 1;

enum class MessageType : std::uint8_t {
    // client to server
    NewOrder = 1,
    CancelOrder = 2,
    ModifyOrder = 3,
    Login = 4,
    // server to client
    LoginAccepted = 101,
    Accepted = 102,
    Rejected = 103,
    Trade = 104,
    Cancelled = 105,
    Modified = 106,
    TopOfBook = 107,
    LevelUpdate = 108,
};

inline constexpr std::uint32_t kLoginMarketData = 0x1;

enum class TradeRole : std::uint8_t { Maker = 0, Taker = 1, Public = 2 };

struct Header {
    std::uint16_t length; // whole message, header included
    MessageType type;
    std::uint8_t version;
    std::uint32_t sequence; // chosen by the client inbound; counts messages outbound
};

struct NewOrder {
    Header header;
    std::uint32_t clientOrderId;
    std::uint32_t symbolId;
    std::int64_t price;
    std::uint32_t quantity;
    std::uint8_t side;
    std::uint8_t orderType;
    std::uint8_t timeInForce;
    std::uint8_t flags;
};

struct CancelOrder {
    Header header;
    std::uint32_t clientOrderId;
    std::uint32_t symbolId;
};

struct ModifyOrder {
    Header header;
    std::uint32_t clientOrderId;
    std::uint32_t symbolId;
    std::int64_t price;
    std::uint32_t quantity;
    std::uint32_t padding;
};

struct Login {
    Header header;
    std::uint32_t clientId;
    std::uint32_t flags;
};

struct LoginAccepted {
    Header header;
    std::uint32_t clientId;
    std::uint32_t padding;
};

// Accepted, Rejected, Cancelled, Modified and Trade share one layout.
struct OrderUpdate {
    Header header;
    std::uint64_t commandSequence;
    std::uint64_t eventSequence;
    std::int64_t price;
    std::uint32_t clientOrderId;
    std::uint32_t symbolId;
    std::uint32_t quantity;
    std::uint32_t remaining;
    std::uint8_t side;
    std::uint8_t detail; // RejectReason, CancelReason or TradeRole, by type
    std::uint8_t padding[6];
};

struct LevelUpdate {
    Header header;
    std::uint64_t commandSequence;
    std::uint64_t eventSequence;
    std::int64_t price;
    std::uint64_t quantity;
    std::uint32_t symbolId;
    std::uint32_t orderCount;
    std::uint8_t side;
    std::uint8_t padding[7];
};

struct TopOfBook {
    Header header;
    std::uint64_t commandSequence;
    std::uint64_t eventSequence;
    std::int64_t bidPrice;
    std::uint64_t bidQuantity;
    std::int64_t askPrice;
    std::uint64_t askQuantity;
    std::uint32_t symbolId;
    std::uint32_t padding;
};

#define ME_WIRE(type, size)                                                                        \
    static_assert(sizeof(type) == (size));                                                         \
    static_assert(std::is_trivially_copyable_v<type> &&                                            \
                  std::has_unique_object_representations_v<type>)
#define ME_AT(type, field, offset) static_assert(offsetof(type, field) == (offset))

ME_WIRE(Header, 8);
ME_AT(Header, length, 0);
ME_AT(Header, type, 2);
ME_AT(Header, version, 3);
ME_AT(Header, sequence, 4);

ME_WIRE(NewOrder, 32);
ME_AT(NewOrder, clientOrderId, 8);
ME_AT(NewOrder, symbolId, 12);
ME_AT(NewOrder, price, 16);
ME_AT(NewOrder, quantity, 24);
ME_AT(NewOrder, side, 28);
ME_AT(NewOrder, orderType, 29);
ME_AT(NewOrder, timeInForce, 30);
ME_AT(NewOrder, flags, 31);

ME_WIRE(CancelOrder, 16);
ME_AT(CancelOrder, clientOrderId, 8);
ME_AT(CancelOrder, symbolId, 12);

ME_WIRE(ModifyOrder, 32);
ME_AT(ModifyOrder, clientOrderId, 8);
ME_AT(ModifyOrder, symbolId, 12);
ME_AT(ModifyOrder, price, 16);
ME_AT(ModifyOrder, quantity, 24);
ME_AT(ModifyOrder, padding, 28);

ME_WIRE(Login, 16);
ME_AT(Login, clientId, 8);
ME_AT(Login, flags, 12);

ME_WIRE(LoginAccepted, 16);
ME_AT(LoginAccepted, clientId, 8);

ME_WIRE(OrderUpdate, 56);
ME_AT(OrderUpdate, commandSequence, 8);
ME_AT(OrderUpdate, eventSequence, 16);
ME_AT(OrderUpdate, price, 24);
ME_AT(OrderUpdate, clientOrderId, 32);
ME_AT(OrderUpdate, symbolId, 36);
ME_AT(OrderUpdate, quantity, 40);
ME_AT(OrderUpdate, remaining, 44);
ME_AT(OrderUpdate, side, 48);
ME_AT(OrderUpdate, detail, 49);

ME_WIRE(LevelUpdate, 56);
ME_AT(LevelUpdate, commandSequence, 8);
ME_AT(LevelUpdate, eventSequence, 16);
ME_AT(LevelUpdate, price, 24);
ME_AT(LevelUpdate, quantity, 32);
ME_AT(LevelUpdate, symbolId, 40);
ME_AT(LevelUpdate, orderCount, 44);
ME_AT(LevelUpdate, side, 48);

ME_WIRE(TopOfBook, 64);
ME_AT(TopOfBook, commandSequence, 8);
ME_AT(TopOfBook, eventSequence, 16);
ME_AT(TopOfBook, bidPrice, 24);
ME_AT(TopOfBook, bidQuantity, 32);
ME_AT(TopOfBook, askPrice, 40);
ME_AT(TopOfBook, askQuantity, 48);
ME_AT(TopOfBook, symbolId, 56);

#undef ME_WIRE
#undef ME_AT

inline constexpr std::size_t kMaxInbound = 32;
inline constexpr std::size_t kMaxOutbound = 64;

} // namespace me::protocol
