// Turns fuzzer bytes into commands and runs both engines on them, with every
// invariant checked after each command.
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "support/differential.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    // Eight bytes per command, over tiny ranges, so that mutations often
    // interact. The high values of each field reach invalid territory.
    constexpr std::size_t kBytes = 8;
    static const me::EngineConfig config{{{0, 0, 15}, {1, -8, 7}}, 12, 3};
    me::Differential<>::Runner runner(config);
    for (; size >= kBytes; data += kBytes, size -= kBytes) {
        me::Command c;
        c.type = static_cast<me::CommandType>(1 + data[0] % 4);
        c.symbolId = (data[0] >> 4) % 3;
        c.clientId = data[1] % 2;
        c.clientOrderId = data[1] >> 3;
        c.side = static_cast<me::Side>(data[2] % 8 == 7 ? 2 : data[2] % 2);
        c.orderType = static_cast<me::OrderType>((data[2] >> 3) % 4 == 3 ? 2 : (data[2] >> 3) % 2);
        c.timeInForce = static_cast<me::TimeInForce>((data[2] >> 5) % 4);
        c.flags = data[3] % 8 == 7 ? 2 : data[3] % 2;
        c.price = static_cast<std::int8_t>(data[4]) % 18;
        std::uint16_t quantity = 0;
        std::memcpy(&quantity, data + 5, sizeof quantity);
        c.quantity = data[7] == 0xFF ? UINT32_MAX : quantity % 64;
        if (const std::string error = runner.step(c, true); !error.empty()) {
            std::fprintf(stderr, "%s\n", error.c_str());
            std::abort();
        }
    }
    return 0;
}
