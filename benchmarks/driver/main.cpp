#include "alloc_count.hpp"
#include "bench_abi.h"
#include "input.hpp"
#include "output.hpp"
#include "platform.hpp"

#include <dlfcn.h>
#include <sys/resource.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr std::size_t CHUNK_RECORDS = 1'000'000; // a multiple of the default sample size
constexpr std::uint64_t CALIBRATION_STEPS = 10'000'000;
constexpr std::uint32_t CALIBRATION_SAMPLES = 5;
constexpr std::uint32_t PHASE_CALIBRATION = 3;

constexpr int EXIT_USAGE = 1;
constexpr int EXIT_INPUT = 2;
constexpr int EXIT_LIBRARY = 3;

constexpr char USAGE[] =
    "Usage: orderbook_bench --lib PATH --info\n"
    "       orderbook_bench --lib PATH --mode check|speed|latency|memory|labels --input FILE|-\n"
    "               [--scenario NAME|all] --out DIR --run-id ID [--window N] [--ops-per-sample N]\n"
    "               [--samples N] [--warmup-ops N] [--latency-stride N] [--latency-repeats N]\n"
    "               [--latency-max-ops N] [--raw-cycles] [--max-footprint-mb N] [--seed N]\n"
    "               [--no-calibration]";

// --------------------------
// Options
// --------------------------

class UsageError : public std::runtime_error {
    public:
        using std::runtime_error::runtime_error;
};

struct Options {
    std::string lib;
    bool info {false};
    std::string modeName;
    std::uint32_t mode {BENCH_MODE_SPEED};
    std::string inputPath;
    std::string scenario;
    std::string outDir;
    std::string runID;
    std::uint32_t window {0};
    std::uint64_t opsPerSample {1'000'000};
    std::uint64_t samples {5};
    std::uint64_t warmupOps {1'000'000};
    std::uint32_t latencyStride {64};
    std::uint32_t latencyRepeats {2};
    std::uint64_t latencyMaxOps {67'108'864};
    bool rawCycles {false};
    std::uint64_t maxFootprintMB {2'048};
    std::uint64_t seed {1};
    bool calibration {true};
};

std::uint64_t parseNumber(const std::string& flag, const std::string& text) {
    char* end {nullptr};
    errno = 0;
    unsigned long long value = std::strtoull(text.c_str(), &end, 10);
    if (text.empty() || text[0] == '-' || *end != '\0' || errno != 0)
        throw UsageError(flag + " needs a number, got '" + text + "'");
    return value;
}

std::uint32_t parseNumber32(const std::string& flag, const std::string& text) {
    std::uint64_t value = parseNumber(flag, text);
    if (value > UINT32_MAX)
        throw UsageError(flag + " is too large");
    return static_cast<std::uint32_t>(value);
}

std::uint32_t parseMode(const std::string& text) {
    static const char* const NAMES[] = {"check", "speed", "latency", "memory", "labels"};
    for (std::uint32_t mode {0}; mode < 5; ++mode)
        if (text == NAMES[mode]) return mode;
    throw UsageError("unknown mode '" + text + "'");
}

Options parseOptions(int argc, char** argv) {
    Options options;

    for (int i {1}; i < argc; ++i) {
        std::string flag = argv[i];

        auto value = [&]() -> std::string {
            if (i + 1 >= argc) throw UsageError(flag + " needs a value");
            return argv[++i];
        };

        if (flag == "--lib") options.lib = value();
        else if (flag == "--info") options.info = true;
        else if (flag == "--mode") {
            options.modeName = value();
            options.mode = parseMode(options.modeName);
        }
        else if (flag == "--input") options.inputPath = value();
        else if (flag == "--scenario") options.scenario = value();
        else if (flag == "--out") options.outDir = value();
        else if (flag == "--run-id") options.runID = value();
        else if (flag == "--window") options.window = parseNumber32(flag, value());
        else if (flag == "--ops-per-sample") options.opsPerSample = parseNumber(flag, value());
        else if (flag == "--samples") options.samples = parseNumber(flag, value());
        else if (flag == "--warmup-ops") options.warmupOps = parseNumber(flag, value());
        else if (flag == "--latency-stride") options.latencyStride = parseNumber32(flag, value());
        else if (flag == "--latency-repeats") options.latencyRepeats = parseNumber32(flag, value());
        else if (flag == "--latency-max-ops") options.latencyMaxOps = parseNumber(flag, value());
        else if (flag == "--raw-cycles") options.rawCycles = true;
        else if (flag == "--max-footprint-mb") options.maxFootprintMB = parseNumber(flag, value());
        else if (flag == "--seed") options.seed = parseNumber(flag, value());
        else if (flag == "--no-calibration") options.calibration = false;
        else throw UsageError("unknown option " + flag);
    }

    if (options.lib.empty())
        throw UsageError("--lib is required");
    if (options.info) return options;

    if (options.modeName.empty()) throw UsageError("--mode is required");
    if (options.inputPath.empty()) throw UsageError("--input is required");
    if (options.outDir.empty()) throw UsageError("--out is required");
    if (options.runID.empty()) throw UsageError("--run-id is required");

    bool isPipe = options.inputPath == "-";
    if (isPipe && (options.mode == BENCH_MODE_CHECK || options.mode == BENCH_MODE_LATENCY))
        throw UsageError("check and latency modes cannot read a pipe");
    if (options.opsPerSample == 0)
        throw UsageError("--ops-per-sample must be positive");
    if (options.latencyStride == 0 || options.latencyRepeats == 0 || options.latencyRepeats > 2)
        throw UsageError("--latency-stride must be positive and --latency-repeats 1 or 2");
    return options;
}

// --------------------------
// Host callbacks
// --------------------------

// What the library reaches through bench_host::ctx
struct Context {
    const Options* options {nullptr};
    input::Input* input {nullptr};
    output::Writer* writer {nullptr};
    std::vector<bench_record> buffer;
    std::uint64_t capBytes {0};
    std::uint64_t peakFootprint {0};
    bool inputFailed {false};
    bool outputFailed {false};
    std::string failure;
};

Context& context(void* ctx) {return *static_cast<Context*>(ctx);}

output::AllocCounts allocCounts() {
    return {alloc::newCalls, alloc::newBytes, alloc::deleteCalls, alloc::liveBytes};
}

std::uint64_t readFootprint(Context& state) {
    std::uint64_t footprint = platform::footprintBytes();
    state.peakFootprint = std::max(state.peakFootprint, footprint);
    return footprint;
}

void failOutput(Context& state, const std::exception& error) {
    if (!state.outputFailed) state.failure = error.what();
    state.outputFailed = true;
}

std::size_t nextSnapshot(void* ctx, const bench_record** out) {
    Context& state = context(ctx);
    if (state.inputFailed) return 0;

    try {
        std::size_t count = state.input->readSnapshot(state.buffer.data(), state.buffer.size());
        *out = state.buffer.data();
        return count;
    } catch (const std::exception& error) {
        state.inputFailed = true;
        state.failure = error.what();
        return 0;
    }
}

std::size_t nextChunk(void* ctx, const bench_record** out) {
    Context& state = context(ctx);
    if (state.inputFailed) return 0;

    try {
        std::size_t count = state.input->readTimed(state.buffer.data(), state.buffer.size());
        *out = state.buffer.data();
        return count;
    } catch (const std::exception& error) {
        state.inputFailed = true;
        state.failure = error.what();
        return 0;
    }
}

int rewindInput(void* ctx) {return context(ctx).input->rewind() ? 0 : 1;}

int memoryOK(void* ctx) {
    Context& state = context(ctx);
    return readFootprint(state) <= state.capBytes ? 1 : 0;
}

std::uint64_t footprint(void* ctx) {return readFootprint(context(ctx));}

void sample(void* ctx, const bench_sample* row) {
    Context& state = context(ctx);
    if (state.outputFailed) return;

    try {
        state.writer->sample(*row);
    } catch (const std::exception& error) {
        failOutput(state, error);
    }
}

void blocks(void* ctx, const std::uint32_t* ticks, std::size_t count) {
    Context& state = context(ctx);
    if (state.outputFailed) return;

    try {
        state.writer->blocks(ticks, count);
    } catch (const std::exception& error) {
        failOutput(state, error);
    }
}

void memoryRow(void* ctx, std::uint64_t op, std::uint64_t ticks, std::uint64_t footprintBytes, std::uint64_t resting) {
    Context& state = context(ctx);
    state.peakFootprint = std::max(state.peakFootprint, footprintBytes);
    if (state.outputFailed) return;

    try {
        state.writer->memoryRow(op, ticks, footprintBytes, resting, allocCounts());
    } catch (const std::exception& error) {
        failOutput(state, error);
    }
}

void hostLatency(void* ctx, const std::uint32_t* r0, const std::uint32_t* r1, const std::uint8_t* kinds,
        const std::uint8_t* allocs, std::size_t n, std::uint64_t overhead, int unitCycles) {
    Context& state = context(ctx);
    if (state.outputFailed) return;

    try {
        latency::Analysis analysis = latency::analyse(r0, r1, kinds, allocs, n);

        output::LatencyMeta meta;
        meta.unitCycles = unitCycles != 0;
        meta.overhead = overhead;
        meta.stride = state.options->latencyStride;
        meta.repeats = analysis.repeats;
        meta.ops = n;
        meta.truncated = state.input->header().timedRecords > state.options->latencyMaxOps;
        state.writer->latency(analysis, meta, r0, r1, state.options->rawCycles);
    } catch (const std::exception& error) {
        failOutput(state, error);
    }
}

void labels(void* ctx, const std::uint8_t* bits, std::size_t n) {
    Context& state = context(ctx);
    if (state.outputFailed) return;

    try {
        state.writer->labels(bits, n);
    } catch (const std::exception& error) {
        failOutput(state, error);
    }
}

void message(void*, const char* text) {
    std::fprintf(stderr, "%s\n", text);
}

// --------------------------
// Calibration
// --------------------------

volatile std::uint64_t calibrationSink;

// A serial chain of dependent multiplies: its time depends only on the machine
[[gnu::noinline]] std::uint64_t calibrationChain(std::uint64_t steps) {
    std::uint64_t x {1};
    for (std::uint64_t i {0}; i < steps; ++i) {
        x = x * 3 + 1;
        asm volatile("" : "+r"(x));
    }
    return x;
}

void runCalibration(output::Writer& writer) {
    for (std::uint32_t i {0}; i < CALIBRATION_SAMPLES; ++i) {
        std::uint32_t cpu0 = platform::cpuNumber();
        platform::Counters before = platform::processCounters();
        std::uint64_t callsBefore = alloc::newCalls;
        std::uint64_t bytesBefore = alloc::newBytes;
        std::uint64_t start = platform::ticks();

        calibrationSink = calibrationChain(CALIBRATION_STEPS);

        std::uint64_t ticks = platform::ticks() - start;
        platform::Counters after = platform::processCounters();
        std::uint32_t cpu1 = platform::cpuNumber();

        bench_sample row {};
        row.variant = "calibration";
        row.phase = PHASE_CALIBRATION;
        row.index = i;
        row.first_op = static_cast<std::uint64_t>(i) * CALIBRATION_STEPS;
        row.ops = CALIBRATION_STEPS;
        row.ticks = ticks;
        row.cycles = after.cycles - before.cycles;
        row.pcycles = after.pcycles - before.pcycles;
        row.instructions = after.instructions - before.instructions;
        row.cpu_ns = after.cpuNs - before.cpuNs;
        row.new_calls = alloc::newCalls - callsBefore;
        row.new_bytes = alloc::newBytes - bytesBefore;
        row.cpu0 = cpu0;
        row.cpu1 = cpu1;
        writer.sample(row);
    }
}

// --------------------------
// Run
// --------------------------

int finish(output::Final& result, int code, const std::string& reason) {
    result.code = code;
    result.reason = reason;

    std::printf("%s\n", output::finalJson(result).c_str());
    std::fflush(stdout);

    if (code == BENCH_SKIPPED) std::fprintf(stderr, "skipped: %s\n", reason.c_str());
    else if (code != 0) std::fprintf(stderr, "ERROR: %s\n", reason.c_str());
    return code;
}

double seconds(const timeval& time) {
    return static_cast<double>(time.tv_sec) + static_cast<double>(time.tv_usec) / 1e6;
}

void printInfo(const bench_info& info) {
    auto text = [](const char* field) {return output::jsonEscape(field ? field : "");};

    std::printf("{\"abi\":%u,\"name\":\"%s\",\"commit\":\"%s\",\"api\":\"%s\",\"flags\":\"%s\",\"caps\":%u,"
            "\"max_band_prices\":%llu,\"max_window\":%u}\n",
            info.abi, text(info.name).c_str(), text(info.commit).c_str(), text(info.api).c_str(),
            text(info.flags).c_str(), info.caps, static_cast<unsigned long long>(info.max_band_prices), info.max_window);
    std::fflush(stdout);
}

int run(const Options& options, output::Final& result) {
    result.mode = options.modeName;
    result.lib = options.lib;

    void* handle = dlopen(options.lib.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!handle) {
        const char* error = dlerror();
        return finish(result, EXIT_LIBRARY, std::string("cannot load the library: ") + (error ? error : options.lib));
    }

    using InfoFn = const bench_info* (*)();
    using RunFn = int (*)(const bench_job*, bench_result*);

    InfoFn infoFn = reinterpret_cast<InfoFn>(dlsym(handle, "bench_lib_info"));
    if (!infoFn)
        return finish(result, EXIT_LIBRARY, "the library has no bench_lib_info");

    const bench_info* info = infoFn();
    if (!info || info->abi != BENCH_ABI_VERSION)
        return finish(result, EXIT_LIBRARY, "the library has a different ABI version");

    if (info->name) result.lib = info->name;
    if (options.info) {
        printInfo(*info);
        return 0;
    }

    bool isScenario = !options.scenario.empty();
    RunFn runEntry = reinterpret_cast<RunFn>(dlsym(handle, isScenario ? "bench_run_scenario" : "bench_run_replay"));
    if (!runEntry)
        return finish(result, BENCH_SKIPPED, isScenario ? "the library has no scenarios" : "the library has no replay");

    std::unique_ptr<input::Input> input;
    try {
        input = input::open(options.inputPath);
    } catch (const std::exception& error) {
        return finish(result, EXIT_INPUT, error.what());
    }

    std::vector<bench_book_config> books;
    for (const bench_book_entry& entry : input->books())
        books.push_back({input->header().tick, entry.min_price, entry.max_price, options.window});

    std::uint32_t tickHz = static_cast<std::uint32_t>(platform::tickHz());
    output::Writer writer(options.outDir, options.runID, result.lib, options.inputPath, tickHz);

    Context state;
    state.options = &options;
    state.input = input.get();
    state.writer = &writer;
    state.buffer.resize(CHUNK_RECORDS);
    state.capBytes = options.maxFootprintMB << 20;

    if (options.calibration && options.mode != BENCH_MODE_CHECK) {
        try {
            runCalibration(writer);
        } catch (const std::exception& error) {
            return finish(result, EXIT_USAGE, error.what());
        }
    }

    bench_host host {};
    host.ctx = &state;
    host.next_snapshot = nextSnapshot;
    host.next_chunk = nextChunk;
    host.rewind = rewindInput;
    host.checkpoints = input->checkpoints().data();
    host.checkpoint_count = input->checkpoints().size();
    host.books = books.data();
    host.book_count = static_cast<std::uint32_t>(books.size());
    host.new_calls = &alloc::newCalls;
    host.new_bytes = &alloc::newBytes;
    host.live_bytes = &alloc::liveBytes;
    host.memory_ok = memoryOK;
    host.footprint = footprint;
    host.sample = sample;
    host.blocks = blocks;
    host.memory_row = memoryRow;
    host.latency = hostLatency;
    host.labels = labels;
    host.message = message;

    bench_job job {};
    job.abi = BENCH_ABI_VERSION;
    job.mode = options.mode;
    job.scenario = isScenario ? options.scenario.c_str() : nullptr;
    job.variant = isScenario ? options.scenario.c_str() : "replay";
    job.ops_per_sample = options.opsPerSample;
    job.samples = options.samples;
    job.warmup_ops = input->isStream() ? 0 : options.warmupOps;
    job.latency_max_ops = options.latencyMaxOps;
    job.seed = options.seed;
    job.latency_stride = options.latencyStride;
    job.latency_repeats = options.latencyRepeats;
    job.window = options.window;
    job.host = &host;

    output::AllocCounts baseline = allocCounts();
    readFootprint(state);

    bench_result libraryResult {};
    int code {0};
    try {
        code = runEntry(&job, &libraryResult);
    } catch (const std::exception& error) {
        code = BENCH_ENGINE_THREW;
        std::snprintf(libraryResult.message, sizeof libraryResult.message, "%s", error.what());
    } catch (...) {
        code = BENCH_ENGINE_THREW;
        std::snprintf(libraryResult.message, sizeof libraryResult.message, "unknown exception");
    }

    readFootprint(state);
    platform::Counters countersAfter = platform::processCounters();

    rusage usage {};
    getrusage(RUSAGE_SELF, &usage);

    output::AllocCounts now = allocCounts();
    result.counts = {now.newCalls - baseline.newCalls, now.newBytes - baseline.newBytes,
            now.deleteCalls - baseline.deleteCalls, now.liveBytes};
    result.peakFootprint = state.peakFootprint;
    result.userSeconds = seconds(usage.ru_utime);
    result.systemSeconds = seconds(usage.ru_stime);
    result.cycles = countersAfter.cycles;
    result.pcycles = countersAfter.pcycles;
    result.instructions = countersAfter.instructions;

    result.ops = libraryResult.ops;
    result.checksum = libraryResult.checksum;
    result.mismatches = libraryResult.mismatches;
    result.firstMismatch = libraryResult.first_mismatch;

    // The end record is the reference for a whole replay; a scenario run brings its own
    bool compare = libraryResult.expected != 0;
    std::uint64_t expected = libraryResult.expected;
    if (!isScenario && input->hasExpectedChecksum()
            && (options.mode == BENCH_MODE_CHECK || libraryResult.ops == input->header().timedRecords)) {
        compare = true;
        expected = input->expectedChecksum();
    }
    result.checksumOK = libraryResult.mismatches == 0 && (!compare || libraryResult.checksum == expected);

    std::string reason = libraryResult.message;
    if (state.inputFailed) return finish(result, EXIT_INPUT, state.failure);
    if (state.outputFailed) return finish(result, EXIT_USAGE, state.failure);

    if (code == 0 && options.mode == BENCH_MODE_CHECK && !result.checksumOK) {
        code = BENCH_CHECK_FAILED;
        if (reason.empty()) reason = libraryResult.mismatches != 0 ? "the replay did not match the book" : "checksum differs from the end record";
    }
    if (code != 0 && code != BENCH_CHECK_FAILED && code != BENCH_MEMORY_CAP && code != BENCH_ENGINE_THREW
            && code != BENCH_SKIPPED) {
        reason = "the library returned " + std::to_string(code) + (reason.empty() ? "" : ": " + reason);
        code = BENCH_ENGINE_THREW;
    }
    return finish(result, code, reason);
}

}

int main(int argc, char** argv) {
    output::Final result;

    Options options;
    try {
        options = parseOptions(argc, argv);
    } catch (const UsageError& error) {
        std::fprintf(stderr, "%s\n", USAGE);
        return finish(result, EXIT_USAGE, error.what());
    }

    alloc::trackLive = options.mode == BENCH_MODE_MEMORY && !options.info;
    platform::setHighQoS();

    return run(options, result);
}
