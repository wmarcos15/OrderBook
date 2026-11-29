#include "alloc_count.hpp"

#include <cstddef>
#include <cstdlib>
#include <new>

#ifdef __APPLE__
#include <malloc/malloc.h>
#else
#include <malloc.h>
#endif

namespace alloc {

std::uint64_t newCalls {0};
std::uint64_t newBytes {0};
std::uint64_t deleteCalls {0};
std::uint64_t liveBytes {0};
bool trackLive {false};

static std::size_t blockSize(void* block) {
#ifdef __APPLE__
    return malloc_size(block);
#else
    return malloc_usable_size(block);
#endif
}

static void* take(std::size_t size, std::size_t alignment) {
    void* block {nullptr};
    if (alignment <= alignof(std::max_align_t)) {
        block = std::malloc(size ? size : 1);
    } else if (posix_memalign(&block, alignment, size ? size : 1) != 0) {
        block = nullptr;
    }
    if (!block) throw std::bad_alloc();

    ++newCalls;
    newBytes += size;
    if (trackLive) liveBytes += blockSize(block);
    return block;
}

static void give(void* block) noexcept {
    if (!block) return;

    ++deleteCalls;
    if (trackLive) {
        std::uint64_t size = blockSize(block);
        liveBytes = size > liveBytes ? 0 : liveBytes - size; // blocks taken before tracking started
    }
    std::free(block);
}

}

void* operator new(std::size_t size) {return alloc::take(size, alignof(std::max_align_t));}
void* operator new(std::size_t size, std::align_val_t alignment) {return alloc::take(size, static_cast<std::size_t>(alignment));}

void operator delete(void* block) noexcept {alloc::give(block);}
void operator delete(void* block, std::size_t) noexcept {alloc::give(block);}
void operator delete(void* block, std::align_val_t) noexcept {alloc::give(block);}
void operator delete(void* block, std::size_t, std::align_val_t) noexcept {alloc::give(block);}

// The array and nothrow forms too: the sanitizers replace them with their own, which do not forward here
void* operator new[](std::size_t size) {return alloc::take(size, alignof(std::max_align_t));}
void* operator new[](std::size_t size, std::align_val_t alignment) {return alloc::take(size, static_cast<std::size_t>(alignment));}

void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return alloc::take(size, alignof(std::max_align_t));
    } catch (...) {
        return nullptr;
    }
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return alloc::take(size, alignof(std::max_align_t));
    } catch (...) {
        return nullptr;
    }
}

void operator delete[](void* block) noexcept {alloc::give(block);}
void operator delete[](void* block, std::size_t) noexcept {alloc::give(block);}
void operator delete[](void* block, std::align_val_t) noexcept {alloc::give(block);}
void operator delete[](void* block, std::size_t, std::align_val_t) noexcept {alloc::give(block);}
void operator delete(void* block, const std::nothrow_t&) noexcept {alloc::give(block);}
void operator delete[](void* block, const std::nothrow_t&) noexcept {alloc::give(block);}
