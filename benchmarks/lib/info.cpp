#include "adapter.hpp"

#define BENCH_STRINGIFY_INNER(x) #x
#define BENCH_STRINGIFY(x) BENCH_STRINGIFY_INNER(x)

// build_libs.sh and CMake pass these as string literals
#ifndef BENCH_LIB_NAME
#define BENCH_LIB_NAME "unnamed"
#endif
#ifndef BENCH_LIB_COMMIT
#define BENCH_LIB_COMMIT "unknown"
#endif
#ifndef BENCH_LIB_FLAGS
#define BENCH_LIB_FLAGS ""
#endif

#ifdef BENCH_LABELS
constexpr std::uint32_t LABEL_CAP = BENCH_CAP_LABELS;
#else
constexpr std::uint32_t LABEL_CAP = 0;
#endif

namespace {

const bench_info INFO = {
    BENCH_ABI_VERSION,
    BENCH_LIB_NAME,
    BENCH_LIB_COMMIT,
    BENCH_STRINGIFY(BENCH_API),
    BENCH_LIB_FLAGS,
    bench::CAPS | LABEL_CAP,
    bench::MAX_BAND_PRICES,
    BENCH_API >= 3 ? bench::MAX_WINDOW : 0
};

} // namespace

extern "C" __attribute__((visibility("default"))) const bench_info* bench_lib_info(void) {
    return &INFO;
}
