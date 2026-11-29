#pragma once
#include "bench_abi.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bench {

// A bench_host that lives in memory: it serves records from vectors and keeps everything the library reports
class TestHost {
public:
    struct MemoryRow {
        std::uint64_t op, ticks, footprint, resting;
    };

    struct LatencyCall {
        std::vector<std::uint32_t> r0, r1;
        std::vector<std::uint8_t> kinds, allocs;
        std::uint64_t overhead;
        int unitCycles;
    };

    // Input
    std::vector<bench_record> snapshot;
    std::vector<bench_record> timed;
    std::vector<bench_checkpoint> checkpoints;
    std::vector<bench_book_config> books;
    std::size_t chunkSize {4'096};
    bool canRewind {true};

    // Counters of the driver's operator new
    std::uint64_t newCalls {0};
    std::uint64_t newBytes {0};
    std::uint64_t liveBytes {0};

    // Answers of memory_ok and footprint. memoryOkCalls counts the questions; once memoryOkLimit
    // questions have been answered, the next ones say no (0 = always yes).
    bool memoryOk {true};
    std::uint64_t footprintBytes {0};
    std::size_t memoryOkLimit {0};

    // Output
    std::vector<bench_sample> samples;
    std::vector<std::string> sampleVariants;
    std::vector<std::vector<std::uint32_t>> blocks;
    std::vector<MemoryRow> memoryRows;
    std::vector<LatencyCall> latencies;
    std::vector<std::uint8_t> labels;
    std::size_t labelCalls {0};
    std::vector<std::string> messages;
    std::size_t memoryOkCalls {0};
    std::size_t rewindCalls {0};

private:
    std::size_t snapshotPos_ {0};
    std::size_t timedPos_ {0};
    bench_host host_ {};

    static TestHost& from(void* ctx) {return *static_cast<TestHost*>(ctx);}

    static std::size_t serve(const std::vector<bench_record>& records, std::size_t& pos,
                             std::size_t chunk, const bench_record** out) {
        std::size_t count = std::min(chunk, records.size() - pos);
        *out = records.data() + pos;
        pos += count;
        return count;
    }

    static std::size_t nextSnapshot(void* ctx, const bench_record** out) {
        TestHost& self = from(ctx);
        return serve(self.snapshot, self.snapshotPos_, self.chunkSize, out);
    }

    static std::size_t nextChunk(void* ctx, const bench_record** out) {
        TestHost& self = from(ctx);
        return serve(self.timed, self.timedPos_, self.chunkSize, out);
    }

    static int rewindAll(void* ctx) {
        TestHost& self = from(ctx);
        ++self.rewindCalls;
        if (!self.canRewind) return 1;

        self.snapshotPos_ = 0;
        self.timedPos_ = 0;
        return 0;
    }

    static int checkMemory(void* ctx) {
        TestHost& self = from(ctx);
        ++self.memoryOkCalls;
        if (self.memoryOkLimit != 0 && self.memoryOkCalls > self.memoryOkLimit) return 0;
        return self.memoryOk ? 1 : 0;
    }

    static std::uint64_t footprint(void* ctx) {return from(ctx).footprintBytes;}

    static void sample(void* ctx, const bench_sample* row) {
        TestHost& self = from(ctx);
        self.samples.push_back(*row);
        self.sampleVariants.push_back(row->variant == nullptr ? "" : row->variant);
    }

    static void block(void* ctx, const std::uint32_t* ticks, std::size_t n) {
        from(ctx).blocks.emplace_back(ticks, ticks + n);
    }

    static void memoryRow(void* ctx, std::uint64_t op, std::uint64_t ticks, std::uint64_t bytes,
                          std::uint64_t resting) {
        from(ctx).memoryRows.push_back({op, ticks, bytes, resting});
    }

    static void latency(void* ctx, const std::uint32_t* r0, const std::uint32_t* r1, const std::uint8_t* kinds,
                        const std::uint8_t* allocs, std::size_t n, std::uint64_t overhead, int unitCycles) {
        from(ctx).latencies.push_back({
            std::vector<std::uint32_t>(r0, r0 + n), std::vector<std::uint32_t>(r1, r1 + n),
            std::vector<std::uint8_t>(kinds, kinds + n), std::vector<std::uint8_t>(allocs, allocs + n),
            overhead, unitCycles});
    }

    static void label(void* ctx, const std::uint8_t* bits, std::size_t n) {
        TestHost& self = from(ctx);
        ++self.labelCalls;
        self.labels.insert(self.labels.end(), bits, bits + n);
    }

    static void message(void* ctx, const char* text) {
        from(ctx).messages.push_back(text);
    }

public:
    TestHost() {
        host_.ctx = this;
        host_.next_snapshot = nextSnapshot;
        host_.next_chunk = nextChunk;
        host_.rewind = rewindAll;
        host_.memory_ok = checkMemory;
        host_.footprint = footprint;
        host_.sample = sample;
        host_.blocks = block;
        host_.memory_row = memoryRow;
        host_.latency = latency;
        host_.labels = label;
        host_.message = message;
    }

    // The host holds its own address
    TestHost(const TestHost&) = delete;
    TestHost& operator=(const TestHost&) = delete;

    // The pointers into the vectors are refreshed on every call, so fill the vectors first
    const bench_host* host() {
        host_.checkpoints = checkpoints.data();
        host_.checkpoint_count = checkpoints.size();
        host_.books = books.data();
        host_.book_count = static_cast<std::uint32_t>(books.size());
        host_.new_calls = &newCalls;
        host_.new_bytes = &newBytes;
        host_.live_bytes = &liveBytes;
        return &host_;
    }

    void restart() {
        snapshotPos_ = 0;
        timedPos_ = 0;
    }
};

} // namespace bench
