#include <gtest/gtest.h>

#include <vector>

#include "protocol/codec.h"

namespace me::protocol {
namespace {

template <typename Message> std::vector<std::byte> bytesOf(const Message& m) {
    const auto b = std::as_bytes(std::span(&m, 1));
    return {b.begin(), b.end()};
}

NewOrder sampleOrder() {
    auto m = make<NewOrder>(MessageType::NewOrder, 77);
    m.clientOrderId = 0x01020304;
    m.symbolId = 5;
    m.price = -2;
    m.quantity = 9;
    m.side = 1;
    m.orderType = 0;
    m.timeInForce = 2;
    m.flags = 1;
    return m;
}

// Spelled out byte by byte, so that a change of layout or byte order fails.
TEST(Codec, NewOrderBytesAreExactlyAsDocumented) {
    const std::vector<unsigned> expected = {
        32,   0,    1,    1,    77,   0,    0,    0,    // length, type, version, sequence
        4,    3,    2,    1,    5,    0,    0,    0,    // order id, symbol
        0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, // price -2
        9,    0,    0,    0,    1,    0,    2,    1};   // quantity, side, type, tif, flags
    const auto actual = bytesOf(sampleOrder());
    ASSERT_EQ(actual.size(), expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i)
        EXPECT_EQ(std::to_integer<unsigned>(actual[i]), expected[i]) << "offset " << i;
}

TEST(Codec, DecodesNewOrder) {
    const auto d = decode(bytesOf(sampleOrder()));
    ASSERT_EQ(d.status, DecodeStatus::Ok);
    EXPECT_EQ(d.consumed, 32U);
    EXPECT_FALSE(d.isLogin);
    EXPECT_EQ(d.command.type, CommandType::NewOrder);
    EXPECT_EQ(d.command.clientOrderId, 0x01020304U);
    EXPECT_EQ(d.command.symbolId, 5U);
    EXPECT_EQ(d.command.price, -2);
    EXPECT_EQ(d.command.quantity, 9U);
    EXPECT_EQ(d.command.side, Side::Sell);
    EXPECT_EQ(d.command.timeInForce, TimeInForce::FOK);
    EXPECT_EQ(d.command.flags, kFlagPostOnly);
}

TEST(Codec, DecodesCancelModifyAndLogin) {
    auto c = make<CancelOrder>(MessageType::CancelOrder);
    c.clientOrderId = 3;
    c.symbolId = 4;
    auto d = decode(bytesOf(c));
    ASSERT_EQ(d.status, DecodeStatus::Ok);
    EXPECT_EQ(d.command.type, CommandType::Cancel);
    EXPECT_EQ(d.command.clientOrderId, 3U);
    EXPECT_EQ(d.command.symbolId, 4U);

    auto m = make<ModifyOrder>(MessageType::ModifyOrder);
    m.price = 6;
    m.quantity = 7;
    d = decode(bytesOf(m));
    ASSERT_EQ(d.status, DecodeStatus::Ok);
    EXPECT_EQ(d.command.type, CommandType::Modify);
    EXPECT_EQ(d.command.price, 6);
    EXPECT_EQ(d.command.quantity, 7U);

    auto l = make<Login>(MessageType::Login);
    l.clientId = 8;
    l.flags = kLoginMarketData;
    d = decode(bytesOf(l));
    ASSERT_EQ(d.status, DecodeStatus::Ok);
    EXPECT_TRUE(d.isLogin);
    EXPECT_EQ(d.loginClientId, 8U);
    EXPECT_EQ(d.loginFlags, kLoginMarketData);
}

TEST(Codec, EveryProperPrefixNeedsMore) {
    const auto bytes = bytesOf(sampleOrder());
    for (std::size_t n = 0; n < bytes.size(); ++n)
        EXPECT_EQ(decode(std::span(bytes).first(n)).status, DecodeStatus::NeedMore) << n;
}

TEST(Codec, RejectsBadHeadersAsSoonAsTheHeaderIsComplete) {
    const auto status = [](auto change) {
        auto m = sampleOrder();
        change(m.header);
        const auto bytes = bytesOf(m);
        return decode(std::span(bytes).first(sizeof(Header))).status;
    };
    EXPECT_EQ(status([](Header&) {}), DecodeStatus::NeedMore);
    EXPECT_EQ(status([](Header& h) { h.version = 2; }), DecodeStatus::Malformed);
    EXPECT_EQ(status([](Header& h) { h.length = 0; }), DecodeStatus::Malformed);
    EXPECT_EQ(status([](Header& h) { h.length = 31; }), DecodeStatus::Malformed);
    EXPECT_EQ(status([](Header& h) { h.length = 65535; }), DecodeStatus::Malformed);
    EXPECT_EQ(status([](Header& h) { h.type = static_cast<MessageType>(0); }),
              DecodeStatus::Malformed);
    // A type that only the server may send.
    EXPECT_EQ(status([](Header& h) { h.type = MessageType::Accepted; }), DecodeStatus::Malformed);
}

TEST(Codec, NonZeroPaddingIsMalformed) {
    auto m = make<ModifyOrder>(MessageType::ModifyOrder);
    m.padding = 1;
    EXPECT_EQ(decode(bytesOf(m)).status, DecodeStatus::Malformed);
    auto l = make<Login>(MessageType::Login);
    l.flags = 2;
    EXPECT_EQ(decode(bytesOf(l)).status, DecodeStatus::Malformed);
}

TEST(Codec, EachSideOfATradeSeesItsOwnOrder) {
    Event e{};
    e.type = EventType::Trade;
    e.side = Side::Buy; // the taker
    e.trade = {100, 5, 1, 11, 7, 2, 22, 8, {}};
    const auto maker = encodeTrade(e, TradeRole::Maker);
    EXPECT_EQ(maker.clientOrderId, 22U);
    EXPECT_EQ(maker.remaining, 8U);
    EXPECT_EQ(maker.side, 1);
    const auto taker = encodeTrade(e, TradeRole::Taker);
    EXPECT_EQ(taker.clientOrderId, 11U);
    EXPECT_EQ(taker.remaining, 7U);
    EXPECT_EQ(taker.side, 0);
    const auto print = encodeTrade(e, TradeRole::Public);
    EXPECT_EQ(print.clientOrderId, 0U);
    EXPECT_EQ(print.remaining, 0U);
    EXPECT_EQ(print.quantity, 5U);
}

} // namespace
} // namespace me::protocol
