// Feeds arbitrary bytes to the decoder the way the gateway does.
#include <cstdlib>

#include "protocol/codec.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    auto rest = std::as_bytes(std::span(data, size));
    for (;;) {
        const auto d = me::protocol::decode(rest);
        if (d.status == me::protocol::DecodeStatus::NeedMore) {
            // Otherwise a client could fill the gateway's buffer for good.
            if (rest.size() >= me::protocol::kMaxInbound) std::abort();
            return 0;
        }
        if (d.status == me::protocol::DecodeStatus::Malformed) return 0;
        if (d.consumed == 0 || d.consumed > rest.size()) std::abort();
        rest = rest.subspan(d.consumed);
    }
}
