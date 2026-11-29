#pragma once
#include "bench_abi.h"
#include "latency_stats.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace output {

constexpr char SAMPLES_HEADER[] = "run_id,lib,input,variant,phase,sample,first_op,ops,ticks,ns,ns_per_op,cycles,pcycles,"
        "instructions,cpu_ns,cpu0,cpu1,new_calls,new_bytes";
constexpr char MEMORY_HEADER[] = "op,ticks,footprint,new_calls,new_bytes,delete_calls,live_bytes,resting";

struct LatencyMeta {
    bool unitCycles {true};
    std::uint64_t overhead {0};
    std::uint32_t stride {0};
    std::size_t repeats {0};
    std::uint64_t ops {0};
    bool truncated {false};
};

// Counters of the replaced operator new and delete at one moment
struct AllocCounts {
    std::uint64_t newCalls {0};
    std::uint64_t newBytes {0};
    std::uint64_t deleteCalls {0};
    std::uint64_t liveBytes {0};
};

// Files of one run inside the session folder. Every file is created when it is first written.
class Writer {
    private:
        std::string dir_;
        std::string runID_;
        std::string lib_;
        std::string input_;
        std::uint32_t tickHz_;
        std::FILE* samples_ {nullptr};
        std::FILE* blocks_ {nullptr};
        std::FILE* memory_ {nullptr};
        std::FILE* labels_ {nullptr};

        std::string path(const std::string& folder, const std::string& suffix) const;
        std::FILE* create(const std::string& folder, const std::string& suffix);
        void write(std::FILE* file, const void* data, std::size_t bytes) const;
        void writeText(const std::string& folder, const std::string& suffix, const std::string& text);

    public:
        Writer(const std::string& dir, const std::string& runID, const std::string& lib,
                const std::string& input, std::uint32_t tickHz);
        Writer(const Writer&) = delete;
        Writer& operator=(const Writer&) = delete;
        ~Writer();

        // Appends to samples.csv, which is shared by the runs of a session
        void sample(const bench_sample& sample);

        // blocks/<run>.u32
        void blocks(const std::uint32_t* ticks, std::size_t count);

        // memory/<run>.csv
        void memoryRow(std::uint64_t op, std::uint64_t ticks, std::uint64_t footprint, std::uint64_t resting,
                const AllocCounts& counts);

        // labels/<run>.u8
        void labels(const std::uint8_t* bits, std::size_t count);

        // latency/<run>.{hist.csv,pct.csv,slow.csv,meta.json}, and .raw.u32 when raw is given
        void latency(const latency::Analysis& analysis, const LatencyMeta& meta,
                const std::uint32_t* r0, const std::uint32_t* r1, bool raw);
};

// The one JSON line the driver prints at the end of every run
struct Final {
    int code {0};
    std::string reason;
    std::string lib;
    std::string mode;
    std::uint64_t ops {0};
    std::uint64_t checksum {0};
    bool checksumOK {true};
    std::uint64_t mismatches {0};
    std::uint64_t firstMismatch {0};
    std::uint64_t peakFootprint {0};
    AllocCounts counts;
    double userSeconds {0};
    double systemSeconds {0};
    std::uint64_t cycles {0};
    std::uint64_t pcycles {0};
    std::uint64_t instructions {0};
};

const char* statusName(int code);
std::string jsonEscape(const std::string& text);
std::string finalJson(const Final& result);

// Quotes the field when it holds a comma, a quote or a line break
std::string csvField(const std::string& text);

}
