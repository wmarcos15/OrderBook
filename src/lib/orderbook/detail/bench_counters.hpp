#pragma once

// Counters for the benchmark label build only. Off, every call is a no-op.
#ifdef ORDERBOOK_BENCH_COUNTERS
#include <cstdint>

namespace orderbook::detail {

struct BenchCounters {
    std::uint64_t windowMoves, levelsMoved, mapLevels, poolChunks, nodeChunks, tablePages, tablePagesFreed, tableMoves, overflowHits;
};

inline BenchCounters benchCounters {};

}

#define ORDERBOOK_COUNT(field, n) (::orderbook::detail::benchCounters.field += (n))
#else
#define ORDERBOOK_COUNT(field, n) ((void)0)
#endif
