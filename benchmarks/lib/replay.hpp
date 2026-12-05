#pragma once
#include <cstdint>

// bench_run_replay (replay.cpp) is declared in bench_abi.h. The bits of a label byte, one per timed op
// of a labels run: what that op caused inside the engine.
namespace bench {

enum Label : std::uint8_t {
    labelAllocation = 1,    // the driver's operator new was called
    labelWindowMove = 2,
    labelMapLevel = 4,      // a level was created outside the window
    labelPoolChunk = 8,
    labelNodeChunk = 16,
    labelTablePage = 32,    // a table page was allocated, freed or moved
    labelTrade = 64,        // one trade or more
    labelTrades = 128       // two trades or more
};

// How many ops pass between two questions to memory_ok and between two rows of the memory pass
constexpr std::uint64_t POLL_OPS = 100'000;

// The speed pass reads the timer once per block of this many ops
constexpr std::uint64_t BLOCK_OPS = 1'000;

}
