// Open-loop load generator. Every request has an intended send time fixed in
// advance by the arrival rate, and latency is measured from that time. If the
// server stalls, requests that should have gone out during the stall are
// charged for the wait, so stalls are not hidden (coordinated omission).
#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <exception>
#include <thread>
#include <vector>

#include <hdr/hdr_histogram.h>

#include "core/random.h"
#include "runtime/thread_util.h"
#include "tools/args.h"
#include "tools/client.h"

namespace {

using me::protocol::MessageType;

struct Operation {
    std::uint32_t orderId = 0;
    bool cancel = false;
    std::uint32_t size = 0;
    std::byte bytes[me::protocol::kMaxInbound]{};
};

struct Plan {
    std::vector<Operation> operations;
    std::vector<std::uint32_t> addOf;    // order id -> operation that sent it
    std::vector<std::uint32_t> cancelOf; // order id -> its cancel, or kNone
};
constexpr std::uint32_t kNone = UINT32_MAX;

template <typename Message> void encode(Operation& op, const Message& m) {
    op.size = sizeof m;
    std::memcpy(op.bytes, &m, sizeof m);
}

// 45% passive, 45% cancel, 10% crossing. Order ids start at firstId so that
// runs against one server do not collide.
Plan makePlan(std::uint64_t count, std::uint64_t seed, std::uint32_t firstId, std::uint32_t symbol,
              me::Price mid) {
    Plan plan;
    plan.operations.reserve(count);
    me::Random random(seed);
    std::vector<std::uint32_t> open;
    for (std::uint64_t i = 0; i < count; ++i) {
        const auto index = static_cast<std::uint32_t>(i);
        Operation op;
        const std::uint64_t kind = random.below(100);
        if (kind >= 45 && kind < 90 && open.size() > 1000) {
            const std::size_t pick = random.below(open.size());
            op.orderId = open[pick];
            open[pick] = open.back();
            open.pop_back();
            op.cancel = true;
            plan.cancelOf[op.orderId] = index;
            auto m = me::protocol::make<me::protocol::CancelOrder>(MessageType::CancelOrder, index);
            m.clientOrderId = firstId + op.orderId;
            m.symbolId = symbol;
            encode(op, m);
        } else {
            op.orderId = static_cast<std::uint32_t>(plan.addOf.size());
            plan.addOf.push_back(index);
            plan.cancelOf.push_back(kNone);
            auto m = me::protocol::make<me::protocol::NewOrder>(MessageType::NewOrder, index);
            m.clientOrderId = firstId + op.orderId;
            m.symbolId = symbol;
            const bool buy = random.chance(50);
            m.side = buy ? 0 : 1;
            if (kind >= 90) {
                m.price = buy ? mid + 100 : mid - 100;
                m.quantity = static_cast<std::uint32_t>(1 + random.below(20));
                m.timeInForce = 1; // IOC
            } else {
                const auto distance =
                    1 + static_cast<me::Price>(std::min(random.below(80), random.below(80)));
                m.price = buy ? mid - distance : mid + distance;
                m.quantity = static_cast<std::uint32_t>(1 + random.below(100));
                open.push_back(op.orderId);
            }
            encode(op, m);
        }
        plan.operations.push_back(op);
    }
    return plan;
}

struct Totals {
    std::uint64_t answered = 0;
    std::uint64_t messages = 0;
    std::uint64_t rejected = 0;
    std::uint64_t lastCommand = 0; // highest command sequence a client has seen
};

} // namespace

int main(int argc, char** argv) {
    const me::Args args(argc, argv);
    if (args.flag("--help")) {
        std::puts("usage: loadgen [--host=A] [--port=N] [--rate=PER_SECOND] [--seconds=N]\n"
                  "               [--connections=N] [--seed=N] [--first-id=N] [--first-client=N]\n"
                  "               [--symbol=N] [--mid=PRICE] [--cpus=SEND,RECEIVE]\n"
                  "               [--ignore-disconnect]");
        return 0;
    }
    const std::uint64_t rate = std::max<std::uint64_t>(1, args.number("--rate", 100000));
    const std::uint64_t seconds = args.number("--seconds", 5);
    const std::uint64_t warmup = rate; // the first second is sent but not recorded
    const std::uint64_t count = rate * seconds + warmup;
    const auto connections =
        static_cast<std::uint32_t>(std::max<std::uint64_t>(1, args.number("--connections", 4)));
    const auto firstId = static_cast<std::uint32_t>(args.number("--first-id", 1));
    const auto firstClient = static_cast<std::uint32_t>(args.number("--first-client", 1));

    try {
        const Plan plan = makePlan(count, args.number("--seed", 1), firstId,
                                   static_cast<std::uint32_t>(args.number("--symbol", 1)),
                                   static_cast<me::Price>(args.number("--mid", 50000)));
        std::vector<me::Client> clients;
        for (std::uint32_t i = 0; i < connections; ++i) {
            clients.emplace_back(args.text("--host", "127.0.0.1"),
                                 static_cast<std::uint16_t>(args.number("--port", 9001)));
            clients.back().login(firstClient + i);
            const auto reply = clients.back().receive(5000);
            if (!reply || reply->header.type != MessageType::LoginAccepted) {
                std::fputs("error: login refused\n", stderr);
                return 1;
            }
        }

        int senderCpu = -1;
        int receiverCpu = -1;
        (void)std::sscanf(args.text("--cpus", "").c_str(), "%d,%d", &senderCpu, &receiverCpu);

        const std::uint64_t start = me::nowNs() + 50'000'000;
        const auto intended = [&](std::uint64_t i) {
            return start + static_cast<std::uint64_t>(static_cast<double>(i) * 1e9 /
                                                      static_cast<double>(rate));
        };
        std::atomic<std::uint64_t> sentAll{0}; // time of the last send, once done
        std::atomic<bool> broken{false};

        std::thread sender([&] {
            if (senderCpu >= 0) me::pinThisThread(senderCpu);
            std::vector<std::vector<std::byte>> pending(connections);
            for (std::uint64_t i = 0; i < count && !broken.load(std::memory_order_relaxed);) {
                std::uint64_t now = me::nowNs();
                while (now < intended(i)) {
                    me::cpuRelax();
                    now = me::nowNs();
                }
                // Everything already due goes out together, as it would from a
                // client catching up. The cap keeps one catch-up bounded.
                for (int n = 0; n < 512 && i < count && intended(i) <= now; ++n, ++i) {
                    const Operation& op = plan.operations[i];
                    // One order always uses one connection, so its cancel cannot
                    // overtake it.
                    auto& buffer = pending[op.orderId % connections];
                    buffer.insert(buffer.end(), op.bytes, op.bytes + op.size);
                }
                for (std::uint32_t c = 0; c < connections; ++c) {
                    if (pending[c].empty()) continue;
                    if (!clients[c].sendBytes(pending[c])) broken.store(true);
                    pending[c].clear();
                }
            }
            sentAll.store(me::nowNs(), std::memory_order_release);
        });

        if (receiverCpu >= 0) me::pinThisThread(receiverCpu);
        hdr_histogram* histogram = nullptr;
        hdr_init(1, 60'000'000'000, 3, &histogram);
        Totals totals;
        const auto answer = [&](std::uint32_t operation, std::uint64_t now) {
            ++totals.answered;
            if (operation < warmup) return;
            const std::uint64_t due = intended(operation);
            hdr_record_value(histogram, static_cast<std::int64_t>(now > due ? now - due : 1));
        };
        // Receiving uses its own buffers: the sender only touches the socket.
        while (totals.answered < count && !broken.load(std::memory_order_relaxed)) {
            const std::uint64_t doneAt = sentAll.load(std::memory_order_acquire);
            if (doneAt != 0 && me::nowNs() - doneAt > 5'000'000'000) break; // lost answers
            for (me::Client& client : clients) {
                if (!client.fill(MSG_DONTWAIT)) {
                    broken.store(true);
                    break;
                }
                const std::uint64_t now = me::nowNs();
                while (const auto message = client.parse()) {
                    ++totals.messages;
                    const auto type = message->header.type;
                    const auto m = message->as<me::protocol::OrderUpdate>();
                    totals.lastCommand = std::max(totals.lastCommand, m.commandSequence);
                    const std::uint32_t order = m.clientOrderId - firstId;
                    if (type == MessageType::Accepted) {
                        answer(plan.addOf[order], now);
                    } else if (type == MessageType::Cancelled &&
                               m.detail == static_cast<std::uint8_t>(me::CancelReason::Requested)) {
                        answer(plan.cancelOf[order], now);
                    } else if (type == MessageType::Rejected) {
                        ++totals.rejected;
                        // A cancel that lost a race with a fill is refused as unknown.
                        const bool unknown =
                            m.detail == static_cast<std::uint8_t>(me::RejectReason::UnknownOrder);
                        answer(unknown ? plan.cancelOf[order] : plan.addOf[order], now);
                    }
                }
            }
        }
        const std::uint64_t end = me::nowNs();
        if (broken.load()) // unblock a sender stuck in send()
            for (me::Client& c : clients) ::shutdown(c.fd(), SHUT_RDWR);
        sender.join();

        const double elapsed = static_cast<double>(end - start) / 1e9;
        std::printf("rate=%" PRIu64 "/s requests=%" PRIu64 " answered=%" PRIu64 " rejected=%" PRIu64
                    " messages=%" PRIu64 " achieved=%.0f/s last_command=%" PRIu64 "\n",
                    rate, count, totals.answered, totals.rejected, totals.messages,
                    static_cast<double>(totals.answered) / elapsed, totals.lastCommand);
        std::printf("latency_us p50=%.1f p99=%.1f p99.9=%.1f max=%.1f samples=%" PRId64 "\n",
                    static_cast<double>(hdr_value_at_percentile(histogram, 50.0)) / 1e3,
                    static_cast<double>(hdr_value_at_percentile(histogram, 99.0)) / 1e3,
                    static_cast<double>(hdr_value_at_percentile(histogram, 99.9)) / 1e3,
                    static_cast<double>(hdr_max(histogram)) / 1e3, histogram->total_count);
        hdr_close(histogram);
        if (broken.load()) {
            std::fputs("connection lost\n", stderr);
            return args.flag("--ignore-disconnect") ? 0 : 1;
        }
        return totals.answered == count ? 0 : 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
