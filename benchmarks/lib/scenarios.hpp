#pragma once
#include "bench_abi.h"

#include <cstdint>
#include <vector>

namespace bench::scenarios {

enum class Family {
    addJoin,
    addNewLevel,
    cancelHead,
    cancelMiddle,
    cancelTail,
    cancelOnly,
    cancelMiss,
    modifyDown,
    modifyPriceExisting,
    modifyPriceNew,
    iocBest,
    sweepWindow,
    sweepMap,
    fokFail,
    depth,
    farAdd,
    windowMove,
    create
};

// One scenario variant. batches is R: the batches in one sample, pinned so that main takes about 20 ms.
// param is the k of a sweep, the number of levels of a depth or a fok, the L of a far add or a window move,
// or the size of a create.
struct Variant {
    const char* name;
    Family family;
    std::uint32_t param;
    std::uint32_t batches;
};

const std::vector<Variant>& variants();

// What bench_run_scenario does. batchesOverride replaces R when it is not 0 (tests and tuning).
int run(const bench_job& job, bench_result& result, std::uint32_t batchesOverride = 0);

} // namespace bench::scenarios
