#pragma once
#include "bench_abi.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace latency {

// 8 sub-buckets per power of two; values below 8 have a bucket each
constexpr std::size_t BUCKETS = 240;
constexpr std::size_t REPEATS = 2;

// Ranks are in parts per 10,000
constexpr std::uint64_t RANK_P50   = 5'000;
constexpr std::uint64_t RANK_P90   = 9'000;
constexpr std::uint64_t RANK_P99   = 9'900;
constexpr std::uint64_t RANK_P999  = 9'990;
constexpr std::uint64_t RANK_P9999 = 9'999;

struct Percentiles {
    std::uint64_t n {0};
    std::uint32_t p50 {0};
    std::uint32_t p90 {0};
    std::uint32_t p99 {0};
    std::uint32_t p999 {0};
    std::uint32_t p9999 {0};
    std::uint32_t max {0};
};

struct SlowOp {
    std::uint64_t index;
    std::uint8_t kind;
    std::uint32_t r0;
    std::uint32_t r1;
    bool recurs;
    bool alloc;
};

struct Analysis {
    std::size_t repeats {1};
    std::array<std::array<std::array<std::uint64_t, BUCKETS>, REPEATS>, BENCH_KINDS> hist {};
    std::array<std::array<Percentiles, REPEATS>, BENCH_KINDS> pct {};
    std::vector<SlowOp> slow; // sorted by index
};

std::size_t bucketOf(std::uint32_t value);
std::uint32_t bucketLow(std::size_t bucket);
std::uint32_t bucketHigh(std::size_t bucket); // exclusive; 2^32 does not fit, so the last bucket is capped

// Sorts the values in place; an empty array gives zeros
Percentiles percentilesOf(std::vector<std::uint32_t>& values);

// r1 may be null (one repeat). Ops of a kind outside BENCH_KINDS are skipped.
// The slow list holds the slowest 0.1% of each kind in either repeat; "recurs" means above
// that kind's p99.9 in both repeats.
Analysis analyse(const std::uint32_t* r0, const std::uint32_t* r1, const std::uint8_t* kinds,
        const std::uint8_t* allocs, std::size_t n);

}
