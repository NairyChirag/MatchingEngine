// The whole server in this process, driven over real sockets. Under
// ThreadSanitizer this checks the synchronisation between all four threads.
#include <gtest/gtest.h>

#include <sys/resource.h>

#include <atomic>
#include <csignal>
#include <map>

#include "ref/reference_engine.h"
#include "server/server.h"
#include "support/differential.h"
#include "support/temp_dir.h"
#include "tools/book_hash.h"
#include "tools/client.h"

namespace me {
namespace {

using namespace protocol;

constexpr int kWait = 5000;

class ServerTest : public ::testing::TestWithParam<Durability> {
protected:
    ServerTest() {
        config.engine = EngineConfig{{{1, 0, 1000}}, 4096, 7};
        config.journalPath = dir.file("engine.journal");
        config.durability = GetParam();
        config.ringCapacity = 1024;
    }
    void start() {
        server = std::make_unique<Server>(config);
        server->start();
    }
    bool stop() {
        server->requestStop();
        return server->join();
    }
    Client connect(std::uint32_t id, std::uint32_t flags = 0) const {
        Client c("127.0.0.1", server->port());
        EXPECT_TRUE(c.login(id, flags));
        const auto reply = c.receive(kWait);
        EXPECT_TRUE(reply && reply->header.type == MessageType::LoginAccepted);
        return c;
    }
    static NewOrder order(std::uint32_t id, Side side, Price price, Quantity quantity) {
        auto m = make<NewOrder>(MessageType::NewOrder);
        m.clientOrderId = id;
        m.symbolId = 1;
        m.side = static_cast<std::uint8_t>(side);
        m.price = price;
        m.quantity = quantity;
        return m;
    }
    static OrderUpdate next(Client& c) {
        const auto m = c.receive(kWait);
        EXPECT_TRUE(m.has_value());
        return m ? m->as<OrderUpdate>() : OrderUpdate{};
    }
    static bool closed(Client& c) {
        while (c.receive(kWait)) {
        }
        return c.closed();
    }

    TempDir dir;
    ServerConfig config;
    std::unique_ptr<Server> server;
};

INSTANTIATE_TEST_SUITE_P(Modes, ServerTest, ::testing::Values(Durability::Async, Durability::Sync),
                         [](const auto& test) {
                             return test.param == Durability::Sync ? "Sync" : "Async";
                         });

TEST_P(ServerTest, OrderTradeCancelRoundTrip) {
    start();
    Client a = connect(1);
    Client b = connect(2);
    a.send(order(10, Side::Sell, 500, 7));
    const auto accepted = next(a);
    EXPECT_EQ(accepted.header.type, MessageType::Accepted);
    EXPECT_EQ(accepted.clientOrderId, 10U);

    b.send(order(20, Side::Buy, 600, 3));
    EXPECT_EQ(next(b).header.type, MessageType::Accepted);
    const auto taker = next(b);
    EXPECT_EQ(taker.header.type, MessageType::Trade);
    EXPECT_EQ(taker.price, 500);
    EXPECT_EQ(taker.clientOrderId, 20U);
    EXPECT_EQ(taker.remaining, 0U);
    const auto maker = next(a);
    EXPECT_EQ(maker.header.type, MessageType::Trade);
    EXPECT_EQ(maker.clientOrderId, 10U);
    EXPECT_EQ(maker.remaining, 4U);
    EXPECT_EQ(maker.eventSequence, taker.eventSequence);

    auto cancel = make<CancelOrder>(MessageType::CancelOrder);
    cancel.clientOrderId = 10;
    cancel.symbolId = 1;
    a.send(cancel);
    const auto cancelled = next(a);
    EXPECT_EQ(cancelled.header.type, MessageType::Cancelled);
    EXPECT_EQ(cancelled.quantity, 4U);
    a.send(cancel);
    const auto rejected = next(a);
    EXPECT_EQ(rejected.header.type, MessageType::Rejected);
    EXPECT_EQ(rejected.detail, static_cast<std::uint8_t>(RejectReason::UnknownOrder));
    EXPECT_TRUE(stop());
}

TEST_P(ServerTest, HandlesMessagesSplitAtEveryByteAndJoinedTogether) {
    start();
    Client c = connect(1);
    const auto one = order(1, Side::Buy, 10, 1);
    const auto bytes = std::as_bytes(std::span(&one, 1));
    for (const std::byte& b : bytes) c.sendBytes(std::span(&b, 1));
    EXPECT_EQ(next(c).clientOrderId, 1U);
    std::vector<NewOrder> many;
    for (std::uint32_t i = 2; i < 500; ++i) many.push_back(order(i, Side::Buy, 10, 1));
    c.sendBytes(std::as_bytes(std::span(many)));
    for (std::uint32_t i = 2; i < 500; ++i) ASSERT_EQ(next(c).clientOrderId, i);
}

TEST_P(ServerTest, OutboundMessagesAreNumberedWithoutGaps) {
    start();
    Client c = connect(1);
    for (std::uint32_t i = 1; i <= 50; ++i) {
        c.send(order(i, Side::Buy, 10, 1));
        ASSERT_EQ(next(c).header.sequence, i + 1); // the login reply was number 1
    }
}

TEST_P(ServerTest, SecondLoginForAConnectedClientIsRefused) {
    start();
    Client first = connect(1);
    Client second("127.0.0.1", server->port());
    second.login(1);
    const auto reply = second.receive(kWait);
    ASSERT_TRUE(reply.has_value());
    EXPECT_EQ(reply->header.type, MessageType::Rejected);
    EXPECT_EQ(reply->as<OrderUpdate>().detail,
              static_cast<std::uint8_t>(RejectReason::ClientAlreadyConnected));
    EXPECT_TRUE(closed(second));
    first.send(order(1, Side::Buy, 10, 1)); // the first is unaffected
    EXPECT_EQ(next(first).header.type, MessageType::Accepted);
}

TEST_P(ServerTest, OrdersSurviveADisconnectAndTheClientMayReturn) {
    start();
    {
        Client a = connect(1);
        a.send(order(1, Side::Sell, 500, 5));
        EXPECT_EQ(next(a).header.type, MessageType::Accepted);
    }
    // The server notices the disconnect in its own time.
    for (int attempt = 0; attempt < 200; ++attempt) {
        Client a("127.0.0.1", server->port());
        a.login(1);
        const auto reply = a.receive(kWait);
        ASSERT_TRUE(reply.has_value());
        if (reply->header.type == MessageType::Rejected) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }
        auto cancel = make<CancelOrder>(MessageType::CancelOrder);
        cancel.clientOrderId = 1;
        cancel.symbolId = 1;
        a.send(cancel);
        EXPECT_EQ(next(a).header.type, MessageType::Cancelled);
        return;
    }
    FAIL() << "client id was never freed";
}

TEST_P(ServerTest, MalformedInputDisconnectsOnlyThatClient) {
    config.loginTimeoutMs = 200;
    start();
    Client good = connect(1);
    {
        Client c = connect(2);
        auto m = order(1, Side::Buy, 10, 1);
        m.header.length = 33;
        c.send(m);
        EXPECT_TRUE(closed(c));
    }
    {
        Client c = connect(3);
        c.login(3); // a second login on one connection
        EXPECT_TRUE(closed(c));
    }
    {
        Client c("127.0.0.1", server->port());
        c.send(order(1, Side::Buy, 10, 1)); // a command before login
        EXPECT_TRUE(closed(c));
    }
    {
        Client c("127.0.0.1", server->port()); // never says anything
        EXPECT_TRUE(closed(c));
    }
    good.send(order(1, Side::Buy, 10, 1));
    EXPECT_EQ(next(good).header.type, MessageType::Accepted);
}

// A client that sends but never reads is cut off; everyone else is served.
TEST_P(ServerTest, SlowClientIsDisconnectedAndDoesNotStallOthers) {
    config.maxClientBacklog = 64 * 1024;
    config.sendBufferBytes = 8 * 1024;
    start();
    Client slow("127.0.0.1", server->port(), 4096);
    slow.login(1);
    std::atomic<bool> cutOff{false};
    std::thread flood([&] {
        std::uint32_t id = 0;
        for (int i = 0; i < 200000; ++i) {
            auto m = order(++id, Side::Buy, 2000, 1); // out of range: rejected
            if (!slow.send(m)) {
                cutOff = true;
                return;
            }
        }
    });
    Client good = connect(2);
    for (std::uint32_t i = 1; i <= 200; ++i) {
        good.send(order(i, Side::Buy, 10, 1));
        ASSERT_EQ(next(good).clientOrderId, i);
    }
    flood.join();
    EXPECT_TRUE(cutOff);
    EXPECT_TRUE(stop());
}

TEST_P(ServerTest, SubscriberRebuildsTheBookFromASnapshotAndUpdates) {
    start();
    Client trader = connect(1);
    Random random(11);
    const auto trade = [&](std::uint32_t from, std::uint32_t to) {
        for (std::uint32_t i = from; i < to; ++i) {
            const Side side = random.chance(50) ? Side::Buy : Side::Sell;
            trader.send(order(i, side, random.between(480, 520), 1 + (i % 9)));
        }
        // Wait until the last one is answered.
        for (;;) {
            const auto m = next(trader);
            if (m.header.type == MessageType::Accepted && m.clientOrderId == to - 1) return;
            if (::testing::Test::HasFailure()) return;
        }
    };
    trade(1, 500);
    Client viewer = connect(2, kLoginMarketData); // joins in the middle
    trade(500, 1000);
    trader.send(order(5000, Side::Buy, 1, 77)); // a marker
    std::map<Price, std::uint64_t> levels[2];
    bool marked = false;
    while (!marked) {
        const auto m = viewer.receive(kWait);
        ASSERT_TRUE(m.has_value());
        if (m->header.type != MessageType::LevelUpdate) continue;
        const auto u = m->as<LevelUpdate>();
        if (u.quantity == 0)
            levels[u.side].erase(u.price);
        else
            levels[u.side][u.price] = u.quantity;
        marked = u.price == 1;
    }
    EXPECT_TRUE(stop());
    std::map<Price, std::uint64_t> expected[2];
    server->engine().forEachOrder(
        [&](std::uint32_t, Side side, Price price, std::uint32_t, std::uint32_t, Quantity remaining,
            Quantity) { expected[static_cast<std::size_t>(side)][price] += remaining; });
    EXPECT_EQ(levels[0], expected[0]);
    EXPECT_EQ(levels[1], expected[1]);
}

// Several clients at once, then a restart. The recovered book must equal the
// one before it, and the reference engine must agree about both.
TEST_P(ServerTest, RestartRebuildsTheSameBookAsTheReference) {
    start();
    std::vector<std::thread> traders;
    for (std::uint32_t id = 1; id <= 4; ++id)
        traders.emplace_back([&, id] {
            Client c = connect(id);
            Random random(id);
            const Profile p{"", config.engine, 450, 550, 1, 300, 50, 25, 20, 0};
            for (int i = 0; i < 2000; ++i) {
                const Command k = randomCommand(random, p);
                if (k.type == CommandType::NewOrder) {
                    auto m = order(k.clientOrderId, k.side, k.price, k.quantity);
                    m.orderType = static_cast<std::uint8_t>(k.orderType);
                    m.timeInForce = static_cast<std::uint8_t>(k.timeInForce);
                    m.flags = k.flags;
                    c.send(m);
                } else if (k.type == CommandType::Cancel) {
                    auto m = make<CancelOrder>(MessageType::CancelOrder);
                    m.clientOrderId = k.clientOrderId;
                    m.symbolId = 1;
                    c.send(m);
                } else {
                    auto m = make<ModifyOrder>(MessageType::ModifyOrder);
                    m.clientOrderId = k.clientOrderId;
                    m.symbolId = 1;
                    m.price = k.price;
                    m.quantity = k.quantity;
                    c.send(m);
                }
            }
            // An unknown symbol marks the end, so nothing sent is lost.
            auto last = order(999999, Side::Buy, 1, 1);
            last.symbolId = 42;
            c.send(last);
            for (;;) {
                const auto m = next(c);
                if (m.clientOrderId == 999999 || ::testing::Test::HasFailure()) return;
            }
        });
    for (std::thread& t : traders) t.join();
    ASSERT_TRUE(stop());
    const std::uint64_t before = hashBook(server->engine());
    const std::uint64_t events = server->engine().eventCount();
    server.reset();

    config.engine.hashSeed = 12345; // must not matter
    const Server restarted(config);
    EXPECT_EQ(restarted.recoveredCommands(), 4U * 2001U);
    EXPECT_EQ(hashBook(restarted.engine()), before);
    EXPECT_EQ(restarted.engine().eventCount(), events);

    HashSink sink;
    ref::ReferenceEngine<HashSink> reference(config.engine, sink);
    scanJournal(config.journalPath, [&](const Command& c) { reference.onCommand(c); });
    EXPECT_EQ(hashBook(reference), before);
    EXPECT_EQ(reference.eventCount(), events);
}

TEST_P(ServerTest, JournalFailureStopsTheEngine) {
    start();
    Client c = connect(1);
    ::signal(SIGXFSZ, SIG_IGN);
    rlimit old{};
    ASSERT_EQ(::getrlimit(RLIMIT_FSIZE, &old), 0);
    const rlimit small{8192, old.rlim_max};
    ASSERT_EQ(::setrlimit(RLIMIT_FSIZE, &small), 0);
    std::uint64_t lastSeen = 0;
    for (std::uint32_t i = 1; i <= 1000 && !server->failed(); ++i) {
        c.send(order(i, Side::Buy, 10, 1));
        if (const auto m = c.receive(200)) lastSeen = m->as<OrderUpdate>().commandSequence;
    }
    const bool ok = server->join();
    ::setrlimit(RLIMIT_FSIZE, &old);
    EXPECT_FALSE(ok);
    server.reset();
    if (GetParam() == Durability::Sync) {
        // Nothing was confirmed that is not on disk.
        EXPECT_GE(scanJournal(config.journalPath, {}).records, lastSeen);
    }
}

} // namespace
} // namespace me
