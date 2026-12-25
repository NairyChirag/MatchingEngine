// Domain types shared by every layer. No I/O, no threads, no allocation.
#pragma once

#include <cstdint>
#include <type_traits>

namespace me {

using Price = std::int64_t;          // ticks, never floating point
using Quantity = std::uint32_t;      // one order
using LevelQuantity = std::uint64_t; // sum over a price level

enum class Side : std::uint8_t { Buy = 0, Sell = 1 };
enum class OrderType : std::uint8_t { Limit = 0, Market = 1 };
enum class TimeInForce : std::uint8_t { GTC = 0, IOC = 1, FOK = 2 };
enum class CommandType : std::uint8_t { NewOrder = 1, Cancel = 2, Modify = 3 };

inline constexpr std::uint8_t kFlagPostOnly = 0x01;

constexpr Side opposite(Side side) noexcept { return side == Side::Buy ? Side::Sell : Side::Buy; }

// Client-chosen identity of an order, packed so one integer compare is enough.
using OrderKey = std::uint64_t;
constexpr OrderKey makeKey(std::uint32_t clientId, std::uint32_t clientOrderId) noexcept {
    return (static_cast<OrderKey>(clientId) << 32) | clientOrderId;
}
constexpr std::uint32_t keyClient(OrderKey key) noexcept {
    return static_cast<std::uint32_t>(key >> 32);
}
constexpr std::uint32_t keyOrder(OrderKey key) noexcept { return static_cast<std::uint32_t>(key); }

// One input to the engine. Enum fields may hold any byte a client sent; the
// engine validates them, so an invalid value becomes a sequenced rejection.
struct Command {
    std::uint64_t sequence = 0;    // assigned by the gateway, starts at 1
    std::uint64_t timestampNs = 0; // gateway receive time; the core never reads a clock
    Price price = 0;               // ignored for Market and Cancel
    std::uint32_t clientId = 0;
    std::uint32_t clientOrderId = 0;
    std::uint32_t symbolId = 0;
    Quantity quantity = 0; // Modify: the new total, including what already filled
    CommandType type = CommandType::NewOrder;
    Side side = Side::Buy;
    OrderType orderType = OrderType::Limit;
    TimeInForce timeInForce = TimeInForce::GTC;
    std::uint8_t flags = 0;
    std::uint8_t reserved[3] = {};
};
static_assert(sizeof(Command) == 48);
static_assert(std::is_trivially_copyable_v<Command>);
static_assert(std::has_unique_object_representations_v<Command>, "no hidden padding");

enum class RejectReason : std::uint8_t {
    None = 0,
    InvalidCommand = 1,
    UnknownSymbol = 2,
    InvalidSide = 3,
    InvalidOrderType = 4,
    InvalidTimeInForce = 5,
    InvalidFlags = 6,
    InvalidQuantity = 7,
    MarketGtc = 8,
    PostOnlyNotAllowed = 9,
    PriceOutOfRange = 10,
    DuplicateOrderId = 11,
    BookFull = 12,
    PostOnlyWouldTrade = 13,
    UnknownOrder = 14,
    // Sent by the gateway in reply to a login, never by the engine.
    ClientAlreadyConnected = 15,
};

enum class CancelReason : std::uint8_t {
    None = 0,
    Requested = 1,
    IocRemainder = 2,
    FokNotFillable = 3,
    ModifiedToFilled = 4, // new total at or below the filled quantity
};

enum class EventType : std::uint8_t {
    Accepted = 1,
    Rejected = 2,
    Trade = 3,
    Cancelled = 4,
    Modified = 5,
    TopOfBook = 6,
    LevelUpdate = 7,
};

// Accepted, Rejected, Cancelled, Modified.
struct OrderInfo {
    std::uint32_t clientId;
    std::uint32_t clientOrderId;
    Price price;
    Quantity quantity;  // total; for Cancelled, the quantity cancelled
    Quantity remaining; // left open after this event
    std::uint8_t reserved[16];
};

struct TradeInfo {
    Price price; // always the resting (maker) order's price
    Quantity quantity;
    std::uint32_t takerClientId;
    std::uint32_t takerOrderId;
    Quantity takerRemaining;
    std::uint32_t makerClientId;
    std::uint32_t makerOrderId;
    Quantity makerRemaining;
    std::uint8_t reserved[4];
};

struct LevelInfo {
    Price price;
    LevelQuantity quantity; // 0 means the level is gone
    std::uint32_t orderCount;
    std::uint8_t reserved[20];
};

// A side with quantity 0 is empty and its price is 0.
struct TopInfo {
    Price bidPrice;
    LevelQuantity bidQuantity;
    Price askPrice;
    LevelQuantity askQuantity;
    std::uint8_t reserved[8];
};

// One output of the engine: exactly one cache line. All bytes are always
// written, so events can be compared and hashed as raw bytes.
struct Event {
    std::uint64_t commandSequence;
    std::uint64_t eventSequence;
    std::uint32_t symbolId;
    EventType type;
    Side side;           // order side; for Trade, the taker's side
    std::uint8_t reason; // RejectReason or CancelReason, by type
    std::uint8_t reserved;
    union {
        OrderInfo order;
        TradeInfo trade;
        LevelInfo level;
        TopInfo top;
    };
};
static_assert(sizeof(Event) == 64);
static_assert(std::is_trivially_copyable_v<Event>);
static_assert(std::has_unique_object_representations_v<OrderInfo> && sizeof(OrderInfo) == 40);
static_assert(std::has_unique_object_representations_v<TradeInfo> && sizeof(TradeInfo) == 40);
static_assert(std::has_unique_object_representations_v<LevelInfo> && sizeof(LevelInfo) == 40);
static_assert(std::has_unique_object_representations_v<TopInfo> && sizeof(TopInfo) == 40);

constexpr bool isValid(Side s) noexcept { return s == Side::Buy || s == Side::Sell; }
constexpr bool isValid(OrderType t) noexcept {
    return t == OrderType::Limit || t == OrderType::Market;
}
constexpr bool isValid(TimeInForce t) noexcept {
    return t == TimeInForce::GTC || t == TimeInForce::IOC || t == TimeInForce::FOK;
}

} // namespace me
