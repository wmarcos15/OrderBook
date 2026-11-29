// Runs the orderbook_bench executable against the fake library
#include "test_replay.hpp"

#include <gtest/gtest.h>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <sys/wait.h>

namespace {

constexpr std::size_t SNAPSHOT = 50;
constexpr std::size_t TIMED = 3'000;

struct Outcome {
    int code {-1};
    std::string out;
    std::string err;

    // The text after "name": in the final JSON line, up to the next comma or brace
    std::string field(const std::string& name) const {
        std::string key = "\"" + name + "\":";
        std::size_t at = out.find(key);
        if (at == std::string::npos) return "";
        at += key.size();
        std::size_t end = out.find_first_of(",}", at);
        std::string value = out.substr(at, end - at);
        if (value.size() >= 2 && value.front() == '"') value = value.substr(1, value.size() - 2);
        return value;
    }
};

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

bool exists(const std::string& path) {return std::ifstream(path).good();}

class CliTest : public ::testing::Test {
protected:
    std::vector<bench_record> snapshot_ = testreplay::makeRecords(SNAPSHOT, 1);
    std::vector<bench_record> timed_ = testreplay::makeRecords(TIMED, 1'000);
    std::string dir_ = testreplay::scratchDir("cli");
    std::string replay_ = dir_ + "/a.rpl";
    std::string session_ = dir_ + "/session";

    void SetUp() override {testreplay::writeFile(replay_, snapshot_, timed_);}

    // A shell command line; its output is captured
    Outcome shell(const std::string& command) {
        Outcome run;
        std::string errPath = dir_ + "/stderr.txt";
        std::FILE* pipe = popen((command + " 2>" + errPath).c_str(), "r");
        if (!pipe) return run;

        char buffer[4096];
        std::size_t count;
        while ((count = std::fread(buffer, 1, sizeof buffer, pipe)) != 0) run.out.append(buffer, count);

        int status = pclose(pipe);
        run.code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        run.err = slurp(errPath);
        return run;
    }

    std::string base(const std::string& mode, const std::string& input) const {
        return std::string(DRIVER_PATH) + " --lib " + FAKE_LIB_PATH + " --mode " + mode + " --input " + input
                + " --out " + session_ + " --run-id r1 --no-calibration";
    }

    Outcome drive(const std::string& mode, const std::string& extra = "") {
        return shell(base(mode, replay_) + " " + extra);
    }
};

// --------------------------
// Arguments, library and input errors
// --------------------------

TEST_F(CliTest, Library_Missing_ExitsThree) {
    Outcome run = shell(std::string(DRIVER_PATH) + " --lib /no/such/lib.dylib --mode speed --input " + replay_
            + " --out " + session_ + " --run-id r1");

    EXPECT_EQ(run.code, 3);
    EXPECT_EQ(run.field("status"), "library");
}

TEST_F(CliTest, Library_NotALibrary_ExitsThree) {
    Outcome run = shell(std::string(DRIVER_PATH) + " --lib " + replay_ + " --info");

    EXPECT_EQ(run.code, 3);
}

TEST_F(CliTest, Flags_Unknown_ExitsOneWithUsage) {
    Outcome run = shell(std::string(DRIVER_PATH) + " --bogus");

    EXPECT_EQ(run.code, 1);
    EXPECT_NE(run.err.find("Usage:"), std::string::npos);
    EXPECT_NE(run.err.find("ERROR: unknown option --bogus"), std::string::npos);
    EXPECT_EQ(run.field("status"), "usage");
}

TEST_F(CliTest, Flags_NoArguments_ExitsOne) {
    EXPECT_EQ(shell(DRIVER_PATH).code, 1);
}

TEST_F(CliTest, Flags_BadNumber_ExitsOne) {
    EXPECT_EQ(drive("speed", "--samples abc").code, 1);
    EXPECT_EQ(drive("speed", "--ops-per-sample 0").code, 1);
}

TEST_F(CliTest, Flags_UnknownMode_ExitsOne) {
    EXPECT_EQ(drive("fast").code, 1);
}

TEST_F(CliTest, Flags_MissingValue_ExitsOne) {
    EXPECT_EQ(shell(std::string(DRIVER_PATH) + " --lib").code, 1);
}

TEST_F(CliTest, Pipe_CheckAndLatencyModes_ExitOne) {
    EXPECT_EQ(shell("cat " + replay_ + " | " + base("check", "-")).code, 1);
    EXPECT_EQ(shell("cat " + replay_ + " | " + base("latency", "-")).code, 1);
}

TEST_F(CliTest, Input_Missing_ExitsTwo) {
    Outcome run = shell(base("speed", dir_ + "/nothing.rpl"));

    EXPECT_EQ(run.code, 2);
    EXPECT_EQ(run.field("status"), "input");
}

TEST_F(CliTest, Input_BadMagic_ExitsTwo) {
    std::ofstream(dir_ + "/bad.rpl", std::ios::binary) << std::string(600, 'x');

    EXPECT_EQ(shell(base("speed", dir_ + "/bad.rpl")).code, 2);
}

TEST_F(CliTest, Input_PipeWithBadHeader_ExitsTwo) {
    EXPECT_EQ(shell("head -c 100 " + replay_ + " | " + base("speed", "-")).code, 2);
}

TEST_F(CliTest, Input_PipeCutInTheRecords_ExitsTwo) {
    EXPECT_EQ(shell("head -c 2000 " + replay_ + " | " + base("speed", "-")).code, 2);
}

// --------------------------
// Info
// --------------------------

TEST_F(CliTest, Info_PrintsTheLibraryInfoAsJson) {
    Outcome run = shell(std::string(DRIVER_PATH) + " --lib " + FAKE_LIB_PATH + " --info");

    EXPECT_EQ(run.code, 0) << run.err << run.out;
    EXPECT_EQ(run.field("name"), "fake");
    EXPECT_EQ(run.field("api"), "fake-api");
    EXPECT_EQ(run.field("max_band_prices"), "1000000");
    EXPECT_EQ(run.field("max_window"), "65536");
}

// --------------------------
// Modes
// --------------------------

TEST_F(CliTest, Check_MatchingChecksum_ExitsZero) {
    Outcome run = drive("check");

    EXPECT_EQ(run.code, 0) << run.err << run.out;
    EXPECT_EQ(run.field("status"), "ok");
    EXPECT_EQ(run.field("ops"), std::to_string(TIMED));
    EXPECT_EQ(run.field("checksum"), std::to_string(testreplay::sumOfIDs(timed_)));
    EXPECT_EQ(run.field("checksum_ok"), "1");
    EXPECT_EQ(run.field("lib"), "fake");
}

TEST_F(CliTest, Check_WrongChecksumInTheFile_ExitsFour) {
    replay::ReplayWriter writer(dir_ + "/wrong.rpl", testreplay::makeHeader(SNAPSHOT, TIMED));
    writer.addSnapshot(snapshot_.data(), snapshot_.size());
    writer.addTimed(timed_.data(), timed_.size());
    writer.finish(testreplay::makeBooks(SNAPSHOT, TIMED), testreplay::makeCheckpoints(), 12'345);

    Outcome run = shell(base("check", dir_ + "/wrong.rpl"));

    EXPECT_EQ(run.code, 4);
    EXPECT_EQ(run.field("status"), "check_failed");
    EXPECT_EQ(run.field("checksum_ok"), "0");
}

TEST_F(CliTest, Speed_ExitsZeroAndWritesSamplesAndBlocks) {
    Outcome run = drive("speed");

    EXPECT_EQ(run.code, 0) << run.err << run.out;
    EXPECT_TRUE(exists(session_ + "/blocks/r1.u32"));

    std::string samples = slurp(session_ + "/samples.csv");
    EXPECT_NE(samples.find("r1,fake," + replay_ + ",replay,0,0,0," + std::to_string(TIMED) + ",24000,"), std::string::npos);
}

TEST_F(CliTest, Speed_WithCalibration_WritesFiveCalibrationSamplesFirst) {
    Outcome run = shell(std::string(DRIVER_PATH) + " --lib " + FAKE_LIB_PATH + " --mode speed --input " + replay_
            + " --out " + session_ + " --run-id r1");

    ASSERT_EQ(run.code, 0);

    std::stringstream samples(slurp(session_ + "/samples.csv"));
    std::string line;
    std::getline(samples, line);
    int calibration {0};
    while (std::getline(samples, line)) {
        if (line.find(",calibration,3,") != std::string::npos) ++calibration;
        else EXPECT_NE(line.find(",replay,0,"), std::string::npos);
    }
    EXPECT_EQ(calibration, 5);
}

TEST_F(CliTest, Speed_Pipe_ReadsTheStreamAndKnowsTheChecksumAtTheEnd) {
    Outcome run = shell("cat " + replay_ + " | " + base("speed", "-"));

    EXPECT_EQ(run.code, 0) << run.err << run.out;
    EXPECT_EQ(run.field("ops"), std::to_string(TIMED));
    EXPECT_EQ(run.field("checksum_ok"), "1");
}

TEST_F(CliTest, Latency_ExitsZeroAndWritesTheFiles) {
    Outcome run = drive("latency", "--raw-cycles");

    EXPECT_EQ(run.code, 0) << run.err << run.out;
    for (const char* suffix : {".hist.csv", ".pct.csv", ".slow.csv", ".meta.json", ".raw.u32"})
        EXPECT_TRUE(exists(session_ + "/latency/r1" + suffix)) << suffix;
    EXPECT_NE(slurp(session_ + "/latency/r1.meta.json").find("\"truncated\":false"), std::string::npos);
}

TEST_F(CliTest, Latency_MoreOpsThanTheCap_IsMarkedTruncated) {
    Outcome run = drive("latency", "--latency-max-ops 1000");

    EXPECT_EQ(run.code, 0) << run.err << run.out;
    EXPECT_NE(slurp(session_ + "/latency/r1.meta.json").find("\"truncated\":true"), std::string::npos);
}

TEST_F(CliTest, Memory_ExitsZeroAndWritesTheRows) {
    Outcome run = drive("memory");

    EXPECT_EQ(run.code, 0) << run.err << run.out;
    EXPECT_TRUE(exists(session_ + "/memory/r1.csv"));
}

TEST_F(CliTest, Memory_LibraryAllocations_GoThroughTheDriversCountingNew) {
#if defined(__SANITIZE_ADDRESS__)
    GTEST_SKIP() << "ASan's runtime takes new and delete of loaded libraries before the driver's own";
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
    GTEST_SKIP() << "ASan's runtime takes new and delete of loaded libraries before the driver's own";
#endif
#endif
    Outcome run = drive("memory");

    ASSERT_EQ(run.code, 0);
    EXPECT_GE(std::stoull(run.field("new_calls")), 100u);
    EXPECT_GE(std::stoull(run.field("new_bytes")), 6'400u);
    EXPECT_GE(std::stoull(run.field("delete_calls")), 50u);
    EXPECT_GT(std::stoull(run.field("live_bytes")), 0u);

    // The second row is written after half of the blocks were freed
    std::stringstream rows(slurp(session_ + "/memory/r1.csv"));
    std::string line, first, second;
    std::getline(rows, line);
    std::getline(rows, first);
    std::getline(rows, second);
    EXPECT_NE(first, second);
    EXPECT_NE(first.find(",7"), std::string::npos);
}

TEST_F(CliTest, Memory_FootprintCapOfOneMegabyte_ExitsFive) {
    Outcome run = drive("memory", "--max-footprint-mb 1");

    EXPECT_EQ(run.code, 5);
    EXPECT_EQ(run.field("status"), "memory_cap");
}

TEST_F(CliTest, Labels_ExitsZeroAndWritesTheBytes) {
    Outcome run = drive("labels");

    EXPECT_EQ(run.code, 0) << run.err << run.out;
    EXPECT_EQ(slurp(session_ + "/labels/r1.u8"), std::string("\x01\x00\x01\x01", 4));
}

// --------------------------
// Scenarios
// --------------------------

TEST_F(CliTest, Scenario_Skipped_ExitsTenWithTheReasonOnStderr) {
    Outcome run = drive("speed", "--scenario skip");

    EXPECT_EQ(run.code, 10);
    EXPECT_NE(run.err.find("depth is not supported"), std::string::npos);
    EXPECT_EQ(run.field("status"), "skipped");
}

TEST_F(CliTest, Scenario_EngineThrows_ExitsSix) {
    Outcome run = drive("speed", "--scenario throw");

    EXPECT_EQ(run.code, 6);
    EXPECT_EQ(run.field("status"), "engine_threw");
    EXPECT_EQ(run.field("reason"), "the engine threw");
}

TEST_F(CliTest, Scenario_CheckFails_ExitsFour) {
    Outcome run = drive("check", "--scenario fail");

    EXPECT_EQ(run.code, 4);
    EXPECT_EQ(run.field("mismatches"), "2");
    EXPECT_EQ(run.field("first_mismatch"), "9");
}

TEST_F(CliTest, Scenario_Other_RunsThroughTheScenarioEntry) {
    Outcome run = drive("speed", "--scenario all");

    EXPECT_EQ(run.code, 0) << run.err << run.out;
    EXPECT_EQ(run.field("ops"), std::to_string(TIMED));
}

}
