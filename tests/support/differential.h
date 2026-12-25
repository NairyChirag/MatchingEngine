// Feeds the same commands to two engines and compares every event byte for
// byte. On a mismatch, shrinks the input to a short list that still fails.
#pragma once

#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "support/auditor.h"
#include "support/inspector.h"
#include "tools/random_commands.h"

namespace me {

struct BufferSink {
    std::vector<Event> events;
    void onEvent(const Event& e) noexcept { events.push_back(e); }
};

struct Failure {
    std::size_t index = 0; // command that exposed it
    std::string message;   // empty means the run passed
    explicit operator bool() const { return !message.empty(); }
};

// `Fast` is a parameter so that the harness can be tested on a broken engine.
template <template <typename> class Fast = MatchingEngine> class Differential {
public:
    // checkEvery: run the slow full invariant check after every nth command.
    Differential(const EngineConfig& config, std::size_t checkEvery)
        : config_(config), checkEvery_(checkEvery) {}

    Failure run(const std::vector<Command>& commands) const {
        Runner runner(config_);
        for (std::size_t i = 0; i < commands.size(); ++i)
            if (std::string e = runner.step(commands[i], i % checkEvery_ == 0); !e.empty())
                return {i, std::move(e)};
        return {};
    }

    // Both engines and the auditor, fed one command at a time.
    class Runner {
    public:
        explicit Runner(const EngineConfig& config)
            : fast_(std::make_unique<Fast<BufferSink>>(config, fastSink_)),
              reference_(config, referenceSink_) {}

        std::string step(Command command, bool fullCheck) {
            command.sequence = ++sequence_;
            fastSink_.events.clear();
            referenceSink_.events.clear();
            fast_->onCommand(command);
            reference_.onCommand(command);
            const auto& a = fastSink_.events;
            const auto& b = referenceSink_.events;
            if (a.size() != b.size())
                return "event counts differ: fast " + std::to_string(a.size()) + ", reference " +
                       std::to_string(b.size());
            if (std::memcmp(a.data(), b.data(), a.size() * sizeof(Event)) != 0)
                return "event contents differ";
            if (std::string e = auditor_.onCommand(command, a); !e.empty()) return "auditor: " + e;
            if (auditor_.openOrders() != reference_.restingOrders() ||
                fast_->restingOrders() != reference_.restingOrders())
                return "resting order counts differ";
            if (fullCheck) {
                if (std::string e = EngineInspector::check(*fast_); !e.empty()) return "fast: " + e;
                if (std::string e = EngineInspector::check(reference_); !e.empty())
                    return "reference: " + e;
            }
            return {};
        }
        [[nodiscard]] std::uint32_t restingOrders() const { return reference_.restingOrders(); }
        [[nodiscard]] const std::vector<Event>& lastEvents() const { return fastSink_.events; }

    private:
        BufferSink fastSink_;
        BufferSink referenceSink_;
        std::unique_ptr<Fast<BufferSink>> fast_;
        ref::ReferenceEngine<BufferSink> reference_;
        Auditor auditor_;
        std::uint64_t sequence_ = 0;
    };

    // Delta debugging: drop ever smaller chunks while the failure remains.
    std::vector<Command> shrink(std::vector<Command> commands) const {
        const Differential strict(config_, 1);
        if (const Failure f = strict.run(commands)) commands.resize(f.index + 1);
        for (std::size_t chunk = commands.size() / 2; chunk > 0;) {
            bool removed = false;
            for (std::size_t at = 0; at + chunk <= commands.size();) {
                std::vector<Command> candidate = commands;
                const auto from = candidate.begin() + static_cast<std::ptrdiff_t>(at);
                candidate.erase(from, from + static_cast<std::ptrdiff_t>(chunk));
                if (const Failure f = strict.run(candidate)) {
                    candidate.resize(f.index + 1);
                    commands = std::move(candidate);
                    removed = true;
                } else {
                    at += chunk;
                }
            }
            if (!removed || chunk > commands.size()) chunk /= 2;
        }
        return commands;
    }

private:
    EngineConfig config_;
    std::size_t checkEvery_;
};

inline std::string describe(const std::vector<Command>& commands) {
    std::string out;
    for (const Command& c : commands) {
        out += "type=" + std::to_string(static_cast<int>(c.type)) +
               " client=" + std::to_string(c.clientId) + " id=" + std::to_string(c.clientOrderId) +
               " symbol=" + std::to_string(c.symbolId) +
               " side=" + std::to_string(static_cast<int>(c.side)) +
               " orderType=" + std::to_string(static_cast<int>(c.orderType)) +
               " tif=" + std::to_string(static_cast<int>(c.timeInForce)) +
               " flags=" + std::to_string(c.flags) + " price=" + std::to_string(c.price) +
               " quantity=" + std::to_string(c.quantity) + "\n";
    }
    return out;
}

} // namespace me
