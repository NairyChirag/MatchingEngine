// Live view of one symbol's book in the terminal, from market data alone.
#include <algorithm>
#include <cstdio>
#include <deque>
#include <exception>
#include <map>
#include <string>

#include "runtime/thread_util.h"
#include "tools/args.h"
#include "tools/client.h"

namespace {

using me::protocol::MessageType;

struct Cell {
    std::uint64_t quantity;
    std::uint32_t orders;
};
struct View {
    std::map<me::Price, Cell> sides[2];
    std::deque<std::string> trades;
    std::uint64_t updates = 0;
    std::uint64_t tradeCount = 0;
    std::uint64_t volume = 0;
};

std::string bar(std::uint64_t quantity, std::uint64_t largest) {
    const std::uint64_t width = largest == 0 ? 0 : (quantity * 24 + largest - 1) / largest;
    return std::string(width, '#');
}

void draw(const View& v, std::uint32_t symbol, int depth, bool clear) {
    std::uint64_t largest = 0;
    const auto& bids = v.sides[0];
    const auto& asks = v.sides[1];
    int n = 0;
    for (auto it = asks.begin(); it != asks.end() && n < depth; ++it, ++n)
        largest = std::max(largest, it->second.quantity);
    n = 0;
    for (auto it = bids.rbegin(); it != bids.rend() && n < depth; ++it, ++n)
        largest = std::max(largest, it->second.quantity);

    if (clear) std::printf("\x1b[H\x1b[2J");
    std::printf("symbol %u   updates %llu   trades %llu   volume %llu\n\n", symbol,
                static_cast<unsigned long long>(v.updates),
                static_cast<unsigned long long>(v.tradeCount),
                static_cast<unsigned long long>(v.volume));
    std::printf("       price    quantity  orders\n");
    const auto row = [&](me::Price price, const Cell& c, const char* colour) {
        std::printf("%s%12lld  %10llu  %6u  %s\x1b[0m\n", colour, static_cast<long long>(price),
                    static_cast<unsigned long long>(c.quantity), c.orders,
                    bar(c.quantity, largest).c_str());
    };
    const auto shown =
        static_cast<std::ptrdiff_t>(std::min(asks.size(), static_cast<std::size_t>(depth)));
    for (auto it = std::make_reverse_iterator(std::next(asks.begin(), shown)); it != asks.rend();
         ++it)
        row(it->first, it->second, "\x1b[31m");
    if (!bids.empty() && !asks.empty())
        std::printf("      ------  spread %lld  ------\n",
                    static_cast<long long>(asks.begin()->first - bids.rbegin()->first));
    n = 0;
    for (auto it = bids.rbegin(); it != bids.rend() && n < depth; ++it, ++n)
        row(it->first, it->second, "\x1b[32m");
    std::printf("\nlast trades\n");
    for (const std::string& t : v.trades) std::printf("  %s\n", t.c_str());
    std::fflush(stdout);
}

} // namespace

int main(int argc, char** argv) {
    const me::Args args(argc, argv);
    if (args.flag("--help")) {
        std::puts("usage: bookview [--host=A] [--port=N] [--client=N] [--symbol=N] [--depth=N]\n"
                  "                [--frames=N]   (stop after N frames, without clearing)");
        return 0;
    }
    const auto symbol = static_cast<std::uint32_t>(args.number("--symbol", 1));
    const int depth = static_cast<int>(args.number("--depth", 10));
    const std::uint64_t frames = args.number("--frames", 0);
    try {
        me::Client client(args.text("--host", "127.0.0.1"),
                          static_cast<std::uint16_t>(args.number("--port", 9001)));
        client.login(static_cast<std::uint32_t>(args.number("--client", 4000000000U)),
                     me::protocol::kLoginMarketData);
        View view;
        std::uint64_t drawn = 0;
        std::uint64_t nextDraw = me::nowNs() + 200'000'000;
        while (!client.closed()) {
            while (const auto message = client.receive(20)) {
                const auto type = message->header.type;
                if (type == MessageType::LevelUpdate) {
                    const auto m = message->as<me::protocol::LevelUpdate>();
                    if (m.symbolId != symbol || m.side > 1) continue;
                    ++view.updates;
                    if (m.quantity == 0)
                        view.sides[m.side].erase(m.price);
                    else
                        view.sides[m.side][m.price] = {m.quantity, m.orderCount};
                } else if (type == MessageType::Trade) {
                    const auto m = message->as<me::protocol::OrderUpdate>();
                    if (m.symbolId != symbol ||
                        m.detail != static_cast<std::uint8_t>(me::protocol::TradeRole::Public))
                        continue;
                    ++view.tradeCount;
                    view.volume += m.quantity;
                    view.trades.push_front(std::string(m.side == 0 ? "buy  " : "sell ") +
                                           std::to_string(m.quantity) + " @ " +
                                           std::to_string(m.price));
                    if (view.trades.size() > 5) view.trades.pop_back();
                } else if (type == MessageType::Rejected) {
                    std::fputs("login refused: client id in use\n", stderr);
                    return 1;
                }
                if (me::nowNs() >= nextDraw) break;
            }
            if (me::nowNs() < nextDraw) continue;
            draw(view, symbol, depth, frames == 0);
            nextDraw = me::nowNs() + 200'000'000;
            if (frames != 0 && ++drawn == frames) return 0;
        }
        std::fputs("connection closed\n", stderr);
        return 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
