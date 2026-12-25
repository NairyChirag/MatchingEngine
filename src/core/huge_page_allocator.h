// Allocator for the engine's few large startup arrays. Asks the kernel to back
// them with 2 MiB pages: with 4 KiB pages a deep book has far more pages than
// the TLB has entries, and nearly every order touched costs a page walk.
#pragma once

#include <cstddef>
#include <cstdlib>
#include <new>
#include <vector>

#if defined(__linux__)
#include <sys/mman.h>
#endif

namespace me {

template <typename T> struct HugePageAllocator {
    using value_type = T;
    static constexpr std::size_t kHugePage = std::size_t{2} << 20;

    HugePageAllocator() = default;
    template <typename U> HugePageAllocator(const HugePageAllocator<U>&) noexcept {}

    T* allocate(std::size_t count) {
        const std::size_t bytes = count * sizeof(T);
        const bool large = bytes >= kHugePage;
        const std::size_t alignment = large ? kHugePage : std::size_t{64};
        void* p = std::aligned_alloc(alignment, (bytes + alignment - 1) / alignment * alignment);
        if (p == nullptr) throw std::bad_alloc();
#if defined(__linux__)
        // A hint. If it is refused the array works the same, on small pages.
        if (large) (void)::madvise(p, bytes, MADV_HUGEPAGE);
#endif
        return static_cast<T*>(p);
    }
    void deallocate(T* p, std::size_t) noexcept { std::free(p); }

    template <typename U> bool operator==(const HugePageAllocator<U>&) const noexcept {
        return true;
    }
};

template <typename T> using HugeVector = std::vector<T, HugePageAllocator<T>>;

} // namespace me
