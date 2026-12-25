#pragma once

#include <pthread.h>
#include <sched.h>

#include <chrono>
#include <cstdint>
#include <thread>

#if defined(__x86_64__)
#include <immintrin.h>
#endif

namespace me {

inline void cpuRelax() noexcept {
#if defined(__x86_64__)
    _mm_pause();
#endif
}

enum class IdleMode : std::uint8_t {
    Spin, // lowest latency, burns a core, makes no system calls
    Yield // gives the core away after a short spin; for tests and small machines
};

class Idle {
public:
    explicit Idle(IdleMode mode) : mode_(mode) {}
    void reset() noexcept { spins_ = 0; }
    void wait() noexcept {
        cpuRelax();
        if (mode_ == IdleMode::Spin || ++spins_ < 200) return;
        if (spins_ < 400)
            std::this_thread::yield();
        else
            std::this_thread::sleep_for(std::chrono::microseconds(50));
    }

private:
    IdleMode mode_;
    std::uint32_t spins_ = 0;
};

// Returns false if the CPU does not exist or is not allowed.
inline bool pinThisThread(int cpu) noexcept {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(static_cast<std::size_t>(cpu), &set);
    return pthread_setaffinity_np(pthread_self(), sizeof set, &set) == 0;
}

inline void nameThisThread(const char* name) noexcept {
    pthread_setname_np(pthread_self(), name); // shows up in perf and top
}

inline std::uint64_t nowNs() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

} // namespace me
