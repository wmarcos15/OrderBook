// A stand-in for a tag library, to test the driver. It does what a library does through the host
// (reads records, reports samples, allocates) and nothing with an order book. The checksum is the
// sum of the IDs of the timed records. The scenario names "skip", "throw" and "fail" make the
// run end with that outcome.
#include "bench_abi.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

#define EXPORT extern "C" __attribute__((visibility("default")))

namespace {

constexpr std::size_t ALLOCATIONS = 100;
constexpr std::size_t ALLOCATION_SIZE = 64;

const bench_info INFO = {BENCH_ABI_VERSION, "fake", "0000000", "fake-api", "-O2", BENCH_CAP_OWNERS, 1'000'000, 65'536};

// Kept alive so the allocations are still there when the memory rows and the result are written, and
// freed when the library is unloaded, so that a leak checker finds nothing
struct Blocks {
    std::vector<char*> list;

    ~Blocks() {
        for (char* block : list) delete[] block;
    }
};

Blocks blocks;

void allocate(const bench_host* host) {
    for (std::size_t i {0}; i < ALLOCATIONS; ++i)
        blocks.list.push_back(new char[ALLOCATION_SIZE]);

    host->memory_row(host->ctx, 1'000, 24, host->footprint(host->ctx), 7);

    for (std::size_t i {0}; i < ALLOCATIONS / 2; ++i)
        delete[] blocks.list[i];
    blocks.list.erase(blocks.list.begin(), blocks.list.begin() + ALLOCATIONS / 2);

    host->memory_row(host->ctx, 2'000, 48, host->footprint(host->ctx), 3);
}

void latencyRows(const bench_host* host, std::size_t ops) {
    std::vector<std::uint32_t> r0(ops), r1(ops);
    std::vector<std::uint8_t> kinds(ops), allocs(ops);
    for (std::size_t i {0}; i < ops; ++i) {
        r0[i] = static_cast<std::uint32_t>(i + 1);
        r1[i] = static_cast<std::uint32_t>(2 * i + 1);
        kinds[i] = static_cast<std::uint8_t>(i % BENCH_KINDS);
        allocs[i] = i % 3 == 0;
    }
    host->latency(host->ctx, r0.data(), r1.data(), kinds.data(), allocs.data(), ops, 5, 1);
}

}

EXPORT const bench_info* bench_lib_info(void) {return &INFO;}

EXPORT int bench_run_replay(const bench_job* job, bench_result* result) {
    const bench_host* host = job->host;
    std::memset(result, 0, sizeof *result);

    if (job->mode == BENCH_MODE_MEMORY && !host->memory_ok(host->ctx)) {
        std::snprintf(result->message, sizeof result->message, "over the footprint cap");
        return BENCH_MEMORY_CAP;
    }

    const bench_record* records {nullptr};
    while (host->next_snapshot(host->ctx, &records) != 0) {}

    std::uint64_t sum {0};
    std::uint64_t ops {0};
    std::size_t count;
    while ((count = host->next_chunk(host->ctx, &records)) != 0) {
        for (std::size_t i {0}; i < count; ++i) sum += records[i].id;
        ops += count;
    }
    result->ops = ops;
    result->checksum = sum;

    if (job->mode == BENCH_MODE_SPEED) {
        bench_sample row {};
        row.variant = job->variant;
        row.phase = 0;
        row.index = 0;
        row.ops = ops;
        row.ticks = 24'000;
        row.new_calls = *host->new_calls;
        host->sample(host->ctx, &row);

        std::uint32_t deltas[3] = {10, 20, 30};
        host->blocks(host->ctx, deltas, 3);
    }
    if (job->mode == BENCH_MODE_MEMORY) allocate(host);
    if (job->mode == BENCH_MODE_LATENCY) latencyRows(host, static_cast<std::size_t>(ops));
    if (job->mode == BENCH_MODE_LABELS) {
        std::uint8_t bits[4] = {1, 0, 1, 1};
        host->labels(host->ctx, bits, 4);
    }
    return BENCH_OK;
}

EXPORT int bench_run_scenario(const bench_job* job, bench_result* result) {
    std::memset(result, 0, sizeof *result);

    if (std::strcmp(job->scenario, "skip") == 0) {
        std::snprintf(result->message, sizeof result->message, "depth is not supported");
        return BENCH_SKIPPED;
    }
    if (std::strcmp(job->scenario, "throw") == 0)
        throw std::runtime_error("the engine threw");
    if (std::strcmp(job->scenario, "fail") == 0) {
        result->mismatches = 2;
        result->first_mismatch = 9;
        std::snprintf(result->message, sizeof result->message, "model differs");
        return BENCH_CHECK_FAILED;
    }
    return bench_run_replay(job, result);
}
