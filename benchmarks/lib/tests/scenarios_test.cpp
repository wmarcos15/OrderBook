#include "adapter.hpp"
#include "scenarios.hpp"
#include "test_host.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace {

constexpr std::int32_t MID = 1'000'000;

// 100 levels a side, one to four orders each: about 500 orders
void fillBackground(bench::TestHost& host) {
    std::uint64_t id {1};

    for (int level {0}; level < 100; ++level) {
        for (int sell {0}; sell < 2; ++sell) {
            for (int n {0}; n <= level % 4; ++n) {
                bench_record record {};
                record.op = BENCH_OP_ADD;
                record.flags = static_cast<std::uint8_t>(sell ? BENCH_FLAG_SELL | BENCH_FLAG_NEW_ID : BENCH_FLAG_NEW_ID);
                record.price = sell ? MID + 1 + level : MID - 1 - level;
                record.qty = static_cast<std::uint32_t>(10 + n + level % 7);
                record.id = id++;
                host.snapshot.push_back(record);
            }
        }
    }
}

// Two levels a side with 1,500 orders each, which hold most of the orders, and 50 small levels a side
void fillSkewedBackground(bench::TestHost& host) {
    std::uint64_t id {1};

    for (int level {0}; level < 52; ++level) {
        for (int sell {0}; sell < 2; ++sell) {
            int count = level < 2 ? 1'500 : 1 + level % 3;

            for (int n {0}; n < count; ++n) {
                bench_record record {};
                record.op = BENCH_OP_ADD;
                record.flags = static_cast<std::uint8_t>(sell ? BENCH_FLAG_SELL | BENCH_FLAG_NEW_ID : BENCH_FLAG_NEW_ID);
                record.price = sell ? MID + 1 + level : MID - 1 - level;
                record.qty = 10;
                record.id = id++;
                host.snapshot.push_back(record);
            }
        }
    }
}

bench_job makeJob(const bench::TestHost& host, const char* scenario, std::uint32_t mode, std::uint64_t samples) {
    bench_job job {};
    job.abi = BENCH_ABI_VERSION;
    job.mode = mode;
    job.scenario = scenario;
    job.variant = scenario;
    job.samples = samples;
    job.seed = 7;
    job.host = const_cast<bench::TestHost&>(host).host();
    return job;
}

// --------------------------
// Check mode
// --------------------------

TEST(Scenarios, EveryVariant_CheckMode_BookEqualsModelAndIsLeftAsFound) {
    for (const auto& variant : bench::scenarios::variants()) {
        bench::TestHost host;
        fillBackground(host);

        bench_job job = makeJob(host, variant.name, BENCH_MODE_CHECK, 3);
        bench_result result {};
        int code = bench::scenarios::run(job, result);

        EXPECT_EQ(code, BENCH_OK) << variant.name << ": " << result.message;
        EXPECT_EQ(result.mismatches, 0u) << variant.name;
        EXPECT_GT(result.ops, 0u) << variant.name;
    }
}

TEST(Scenarios, CancelFamilies_SkewedBackground_CheckModeHasNoMismatches) {
    for (const char* name : {"cancel_head", "cancel_middle", "cancel_tail", "cancel_only"}) {
        bench::TestHost host;
        fillSkewedBackground(host);

        bench_job job = makeJob(host, name, BENCH_MODE_CHECK, 3);
        bench_result result {};

        EXPECT_EQ(bench::scenarios::run(job, result), BENCH_OK) << name << ": " << result.message;
        EXPECT_EQ(result.mismatches, 0u) << name;
        EXPECT_GT(result.ops, 0u) << name;
    }
}

TEST(Scenarios, All_CheckMode_RunsEveryVariantInOneJob) {
    bench::TestHost host;
    fillBackground(host);

    bench_job job = makeJob(host, "all", BENCH_MODE_CHECK, 1);
    bench_result result {};

    EXPECT_EQ(bench::scenarios::run(job, result), BENCH_OK) << result.message;
    EXPECT_EQ(result.mismatches, 0u);
}

TEST(Scenarios, UnknownScenario_Run_IsSkipped) {
    bench::TestHost host;
    fillBackground(host);

    bench_job job = makeJob(host, "nothing_like_this", BENCH_MODE_CHECK, 1);
    bench_result result {};

    EXPECT_EQ(bench::scenarios::run(job, result), BENCH_SKIPPED);
    EXPECT_NE(std::string(result.message), "");
}

TEST(Scenarios, LatencyMode_Run_IsSkipped) {
    bench::TestHost host;
    fillBackground(host);

    bench_job job = makeJob(host, "add_join", BENCH_MODE_LATENCY, 1);
    bench_result result {};

    EXPECT_EQ(bench::scenarios::run(job, result), BENCH_SKIPPED);
}

TEST(Scenarios, EmptyBackground_BackgroundVariant_IsSkippedWithAReason) {
    bench::TestHost host;

    bench_job job = makeJob(host, "add_join", BENCH_MODE_CHECK, 1);
    bench_result result {};

    EXPECT_EQ(bench::scenarios::run(job, result), BENCH_SKIPPED);
    EXPECT_FALSE(host.messages.empty());
}

TEST(Scenarios, WindowMove_LevelsAboveHalfTheWindow_IsSkipped) {
    bench::TestHost host;

    bench_job job = makeJob(host, "window_move_32k", BENCH_MODE_CHECK, 1);
    job.window = 16'384;
    bench_result result {};

    EXPECT_EQ(bench::scenarios::run(job, result), BENCH_SKIPPED);
}

TEST(Scenarios, WindowAboveTheLimit_Run_IsSkippedBeforeBuildingAnything) {
    bench::TestHost host;
    fillBackground(host);

    bench_job job = makeJob(host, "add_join", BENCH_MODE_CHECK, 1);
    job.window = bench::MAX_WINDOW * 2;
    bench_result result {};

    EXPECT_EQ(bench::scenarios::run(job, result), BENCH_SKIPPED);
}

TEST(Scenarios, WindowAtTheLimit_AddJoin_Runs) {
    bench::TestHost host;
    fillBackground(host);

    bench_job job = makeJob(host, "add_join", BENCH_MODE_CHECK, 1);
    job.window = bench::MAX_WINDOW;
    bench_result result {};

    EXPECT_EQ(bench::scenarios::run(job, result), BENCH_OK) << result.message;
}

TEST(Scenarios, MapVariants_WindowAboveTheDefault_AreSkippedWithAReason) {
    for (const char* name : {"sweep_map_16", "far_add_map_1k"}) {
        bench::TestHost host;
        fillBackground(host);

        bench_job job = makeJob(host, name, BENCH_MODE_CHECK, 1);
        job.window = 131'072;
        bench_result result {};

        EXPECT_EQ(bench::scenarios::run(job, result), BENCH_SKIPPED) << name;

        bool explained {false};
        for (const std::string& message : host.messages)
            if (message.find("would hold the levels") != std::string::npos) explained = true;
        EXPECT_TRUE(explained) << name;
    }
}

// --------------------------
// Speed mode
// --------------------------

TEST(Scenarios, SpeedMode_TwoRuns_HaveTheSameOpsPerSample) {
    for (const char* name : {"add_join", "cancel_head", "modify_price_new", "ioc_best", "sweep_window_16", "window_move_56"}) {
        std::vector<std::uint64_t> ops[2];

        for (int run {0}; run < 2; ++run) {
            bench::TestHost host;
            fillBackground(host);

            bench_job job = makeJob(host, name, BENCH_MODE_SPEED, 3);
            bench_result result {};
            ASSERT_EQ(bench::scenarios::run(job, result, 4), BENCH_OK) << name << ": " << result.message;

            for (const bench_sample& row : host.samples) ops[run].push_back(row.ops);
        }

        EXPECT_FALSE(ops[0].empty()) << name;
        EXPECT_EQ(ops[0], ops[1]) << name;
    }
}

TEST(Scenarios, CancelOnly_SpeedMode_TwoRunsHaveTheSameOpsPerSample) {
    std::vector<std::uint64_t> ops[2];

    for (int run {0}; run < 2; ++run) {
        bench::TestHost host;
        fillSkewedBackground(host);

        bench_job job = makeJob(host, "cancel_only", BENCH_MODE_SPEED, 3);
        bench_result result {};
        ASSERT_EQ(bench::scenarios::run(job, result, 4), BENCH_OK) << result.message;

        for (const bench_sample& row : host.samples) ops[run].push_back(row.ops);
    }

    EXPECT_FALSE(ops[0].empty());
    EXPECT_EQ(ops[0], ops[1]);
}

TEST(Scenarios, SpeedMode_AddJoin_ReportsBothHalvesOfEverySample) {
    bench::TestHost host;
    fillBackground(host);

    bench_job job = makeJob(host, "add_join", BENCH_MODE_SPEED, 3);
    bench_result result {};
    ASSERT_EQ(bench::scenarios::run(job, result, 2), BENCH_OK);

    ASSERT_EQ(host.samples.size(), 6u);
    for (std::size_t i {0}; i < host.samples.size(); ++i) {
        EXPECT_EQ(host.samples[i].phase, i % 2 == 0 ? 1u : 2u);
        EXPECT_EQ(host.samples[i].index, i / 2);
        EXPECT_EQ(host.samples[i].ops, 512u);
        EXPECT_GT(host.samples[i].ticks, 0u);
    }
    EXPECT_EQ(host.sampleVariants[0], "add_join@typical");
}

TEST(Scenarios, SpeedMode_CancelMiss_HasNoUndoRows) {
    bench::TestHost host;
    fillBackground(host);

    bench_job job = makeJob(host, "cancel_miss", BENCH_MODE_SPEED, 2);
    bench_result result {};
    ASSERT_EQ(bench::scenarios::run(job, result, 2), BENCH_OK) << result.message;

    ASSERT_EQ(host.samples.size(), 2u);
    for (const bench_sample& row : host.samples) EXPECT_EQ(row.phase, 1u);
}

TEST(Scenarios, SpeedMode_MemoryCap_StopsWithMemoryCap) {
    bench::TestHost host;
    fillBackground(host);
    host.memoryOk = false;

    bench_job job = makeJob(host, "add_join", BENCH_MODE_SPEED, 3);
    bench_result result {};

    EXPECT_EQ(bench::scenarios::run(job, result, 2), BENCH_MEMORY_CAP);
}

TEST(Scenarios, SpeedMode_Create_ReportsNewBytes) {
    bench::TestHost host;
    bench_job job = makeJob(host, "create_16k", BENCH_MODE_SPEED, 1);
    bench_result result {};

    // The host's counters do not move by themselves; a run must still complete and report both halves
    ASSERT_EQ(bench::scenarios::run(job, result, 1), BENCH_OK) << result.message;
    ASSERT_EQ(host.samples.size(), 2u);
    EXPECT_EQ(host.samples[0].ops, 16u);
    EXPECT_EQ(host.sampleVariants[0], "create_16k@none");
}

#ifdef ORDERBOOK_BENCH_COUNTERS

// --------------------------
// Labels build
// --------------------------

// "labels name phase batch=N windowMoves=A levelsMoved=B mapLevels=C"
std::uint64_t field(const std::string& message, const std::string& key) {
    std::size_t at = message.find(key + "=");
    return std::stoull(message.substr(at + key.size() + 1));
}

std::vector<std::string> labelMessages(const bench::TestHost& host, const std::string& name, const std::string& phase) {
    std::vector<std::string> out;
    for (const std::string& message : host.messages)
        if (message.rfind("labels " + name + " " + phase + " ", 0) == 0) out.push_back(message);
    return out;
}

TEST(ScenariosLabels, SweepMap_DoAndUndo_UseTheMapAndNeverMoveTheWindow) {
    bench::TestHost host;
    fillBackground(host);

    bench_job job = makeJob(host, "sweep_map_16", BENCH_MODE_LABELS, 4);
    bench_result result {};
    ASSERT_EQ(bench::scenarios::run(job, result), BENCH_OK) << result.message;

    auto dos = labelMessages(host, "sweep_map_16@typical", "do");
    auto undos = labelMessages(host, "sweep_map_16@typical", "undo");
    ASSERT_EQ(dos.size(), 4u);

    for (const std::string& message : dos) EXPECT_EQ(field(message, "windowMoves"), 0u) << message;
    for (const std::string& message : undos) {
        EXPECT_EQ(field(message, "windowMoves"), 0u) << message;
        EXPECT_EQ(field(message, "mapLevels"), 16u) << message;
    }
}

TEST(ScenariosLabels, SweepWindow_Undo_NeverCreatesMapLevels) {
    bench::TestHost host;
    fillBackground(host);

    bench_job job = makeJob(host, "sweep_window_16", BENCH_MODE_LABELS, 4);
    bench_result result {};
    ASSERT_EQ(bench::scenarios::run(job, result), BENCH_OK) << result.message;

    for (const std::string& message : labelMessages(host, "sweep_window_16@typical", "undo"))
        EXPECT_EQ(field(message, "mapLevels"), 0u) << message;
}

TEST(ScenariosLabels, WindowMove32k_EveryAdd_MovesThirtyTwoThousandLevels) {
    bench::TestHost host;

    bench_job job = makeJob(host, "window_move_32k", BENCH_MODE_LABELS, 3);
    bench_result result {};
    ASSERT_EQ(bench::scenarios::run(job, result), BENCH_OK) << result.message;

    // The do half is two adds: one move out of the window and one back
    auto dos = labelMessages(host, "window_move_32k@none", "do");
    ASSERT_EQ(dos.size(), 3u);
    for (const std::string& message : dos) {
        EXPECT_EQ(field(message, "windowMoves"), 2u) << message;
        EXPECT_EQ(field(message, "levelsMoved"), 64'000u) << message;
    }
}

#else

TEST(Scenarios, LabelsMode_WithoutCounters_IsSkipped) {
    bench::TestHost host;
    fillBackground(host);

    bench_job job = makeJob(host, "sweep_map_16", BENCH_MODE_LABELS, 1);
    bench_result result {};

    EXPECT_EQ(bench::scenarios::run(job, result), BENCH_SKIPPED);
}

#endif

} // namespace
