// Loops one scenario variant or a replay file for a few seconds, so that a sampling profiler can be
// attached to it. The measured loops are the ones the libraries use for speed runs: each is in a
// function whose name starts with "timed" and that is never inlined, so breakdown.py can keep the
// samples under it and drop the rest (setup, the snapshot, the model that checks the results).
#include "bench_abi.h"
#include "input.hpp"
#include "scenarios.hpp"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using Clock = std::chrono::steady_clock;

extern "C" int bench_run_replay(const bench_job* job, bench_result* result);

constexpr double DEFAULT_SECONDS = 5.0;
constexpr std::size_t CHUNK_RECORDS = 1'048'576;
constexpr std::uint64_t OPS_PER_SAMPLE = 100'000;
constexpr std::uint64_t ENDLESS = 1'000'000'000'000;

// --------------------------
// Host
// --------------------------

// What the library reaches through bench_host::ctx
struct Context {
    input::Input* input {nullptr};
    std::vector<bench_record> buffer;
    Clock::time_point end;
    std::uint64_t ops {0};
    std::string failure;
};

Context& context(void* ctx) {return *static_cast<Context*>(ctx);}

// Reads one section; an input that fails ends the section and keeps the reason
template<class Read>
std::size_t readSection(void* ctx, const bench_record** out, Read read) {
    Context& state = context(ctx);
    if (!state.failure.empty()) return 0;

    try {
        std::size_t count = read(*state.input, state.buffer.data(), state.buffer.size());
        *out = state.buffer.data();
        return count;
    } catch (const std::exception& error) {
        state.failure = error.what();
        return 0;
    }
}

std::size_t nextSnapshot(void* ctx, const bench_record** out) {
    return readSection(ctx, out, [](input::Input& input, bench_record* buffer, std::size_t size) {
        return input.readSnapshot(buffer, size);
    });
}

std::size_t nextChunk(void* ctx, const bench_record** out) {
    return readSection(ctx, out, [](input::Input& input, bench_record* buffer, std::size_t size) {
        return input.readTimed(buffer, size);
    });
}

int rewindInput(void* ctx) {return context(ctx).input->rewind() ? 0 : 1;}

// The run ends when the time is up: the libraries stop with BENCH_MEMORY_CAP when this says no
int timeLeft(void* ctx) {return Clock::now() < context(ctx).end ? 1 : 0;}

std::uint64_t noFootprint(void*) {return 0;}

void takeSample(void* ctx, const bench_sample* row) {context(ctx).ops += row->ops;}

void dropBlocks(void*, const std::uint32_t*, std::size_t) {}
void dropMemoryRow(void*, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t) {}

void dropMessage(void*, const char*) {}

// --------------------------
// Run
// --------------------------

int printUsage() {
    std::cerr << "Usage: orderbook_profile <scenario[@tag]|replay> <seconds> --input FILE [--window N]\n"
            << "  scenario: a variant of lib/scenarios.cpp; --input is the background file\n"
            << "  replay:   --input is the replay, played again from the start until the time is up\n";
    return EXIT_FAILURE;
}

struct Options {
    std::string operation;
    double seconds {DEFAULT_SECONDS};
    std::string inputPath;
    std::uint32_t window {0};
};

bool parse(int argc, char** argv, Options& options) {
    std::vector<std::string> positional;
    for (int i {1}; i < argc; ++i) {
        std::string argument = argv[i];
        if (argument == "--input" && i + 1 < argc) options.inputPath = argv[++i];
        else if (argument == "--window" && i + 1 < argc) options.window = static_cast<std::uint32_t>(std::atoi(argv[++i]));
        else if (argument.rfind("--", 0) == 0) return false;
        else positional.push_back(argument);
    }

    if (positional.empty() || positional.size() > 2 || options.inputPath.empty()) return false;

    options.operation = positional[0];
    if (positional.size() == 2) options.seconds = std::atof(positional[1].c_str());
    return options.seconds > 0;
}

int main(int argc, char** argv) {
    Options options;
    if (!parse(argc, argv, options)) return printUsage();

    std::unique_ptr<input::Input> input;
    try {
        input = input::open(options.inputPath);
    } catch (const std::exception& error) {
        std::cerr << "ERROR: " << error.what() << '\n';
        return EXIT_FAILURE;
    }

    std::vector<bench_book_config> books;
    for (const bench_book_entry& entry : input->books())
        books.push_back({input->header().tick, entry.min_price, entry.max_price, options.window});

    Context state;
    state.input = input.get();
    state.buffer.resize(CHUNK_RECORDS);
    state.end = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(options.seconds));

    // The profiler wants no calibration and no per-op records, only the loops
    std::uint64_t zero {0};
    bench_host host {};
    host.ctx = &state;
    host.next_snapshot = nextSnapshot;
    host.next_chunk = nextChunk;
    host.rewind = rewindInput;
    host.checkpoints = input->checkpoints().data();
    host.checkpoint_count = input->checkpoints().size();
    host.books = books.data();
    host.book_count = static_cast<std::uint32_t>(books.size());
    host.new_calls = &zero;
    host.new_bytes = &zero;
    host.live_bytes = &zero;
    host.memory_ok = timeLeft;
    host.footprint = noFootprint;
    host.sample = takeSample;
    host.blocks = dropBlocks;
    host.memory_row = dropMemoryRow;
    host.message = dropMessage;

    const bool isReplay = options.operation == "replay";
    const std::string scenario = options.operation;

    bench_job job {};
    job.abi = BENCH_ABI_VERSION;
    job.mode = BENCH_MODE_SPEED;
    job.scenario = scenario.c_str();
    job.variant = "profile";
    job.ops_per_sample = OPS_PER_SAMPLE;
    job.samples = ENDLESS;
    job.warmup_ops = 0;
    job.window = options.window;
    job.host = &host;

    bench_result result {};
    int status {BENCH_OK};
    std::uint64_t runs {0};

    // A replay shorter than the time is played again; a scenario runs until the time is up
    do {
        if (runs > 0 && !input->rewind()) break;
        ++runs;

        // Speed passes of a replay stop at the end of the input; the cap is the clock
        status = isReplay ? bench_run_replay(&job, &result) : bench::scenarios::run(job, result);
        if (status != BENCH_OK && status != BENCH_MEMORY_CAP) break;
    } while (isReplay && Clock::now() < state.end);

    if (!state.failure.empty()) {
        std::cerr << "ERROR: " << state.failure << '\n';
        return EXIT_FAILURE;
    }
    if (status != BENCH_OK && status != BENCH_MEMORY_CAP) {
        std::cerr << "ERROR: status " << status << ": " << result.message << '\n';
        return EXIT_FAILURE;
    }

    std::cout << "Ops: " << state.ops << " in " << runs << " run(s), checksum " << result.checksum << '\n';
    return EXIT_SUCCESS;
}
