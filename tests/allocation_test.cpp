// Replaces global new and delete to count allocations. A separate executable,
// because the replacement applies to the whole program.
#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <new>

#include "core/matching_engine.h"
#include "support/differential.h"

namespace {
std::atomic<std::uint64_t> allocations{0};

void* counted(std::size_t size) {
    allocations.fetch_add(1, std::memory_order_relaxed);
    if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
    throw std::bad_alloc();
}
} // namespace

void* operator new(std::size_t size) { return counted(size); }
void* operator new[](std::size_t size) { return counted(size); }
// The library's own nothrow forms would not pair with the deletes below.
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    allocations.fetch_add(1, std::memory_order_relaxed);
    return std::malloc(size == 0 ? 1 : size);
}
void* operator new[](std::size_t size, const std::nothrow_t& tag) noexcept {
    return operator new(size, tag);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace me {
namespace {

struct CountingSink {
    std::uint64_t events = 0;
    void onEvent(const Event&) noexcept { ++events; }
};

TEST(Allocation, OnCommandNeverAllocates) {
    const Profile p{"", {{{1, 0, 999}, {2, 0, 999}}, 1024, 1}, 400, 600, 4, 2000, 100, 25, 15, 3};
    Random random(5);
    std::vector<Command> commands;
    for (int i = 0; i < 500000; ++i) commands.push_back(randomCommand(random, p));

    CountingSink sink;
    MatchingEngine<CountingSink> engine(p.config, sink);
    const std::uint64_t before = allocations.load();
    ASSERT_GT(before, 0U) << "the counter is not hooked up";
    for (const Command& c : commands) engine.onCommand(c);
    EXPECT_EQ(allocations.load() - before, 0U);
    EXPECT_GT(sink.events, commands.size());
}

} // namespace
} // namespace me
