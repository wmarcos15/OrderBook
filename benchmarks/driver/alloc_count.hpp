#pragma once
#include <cstdint>

// Counts of the replaced operator new and delete. They live in the driver executable, so the
// allocations of a library loaded with dlopen go through them too. Nothing here is atomic: the
// driver and the engine run on one thread.
namespace alloc {

extern std::uint64_t newCalls;
extern std::uint64_t newBytes;
extern std::uint64_t deleteCalls;

// Bytes the allocator holds for live blocks; only kept while trackLive is on, because it asks
// the allocator for the size of every block
extern std::uint64_t liveBytes;
extern bool trackLive;

}
