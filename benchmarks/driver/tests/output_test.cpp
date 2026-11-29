#include "output.hpp"
#include "test_replay.hpp"

#include <gtest/gtest.h>

#include <cstring>
#include <fstream>
#include <sstream>

namespace {

constexpr std::uint32_t TICK_HZ = 24'000'000;

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

std::vector<std::string> lines(const std::string& text) {
    std::vector<std::string> result;
    std::stringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) result.push_back(line);
    return result;
}

bench_sample makeSample() {
    bench_sample row {};
    row.variant = "replay";
    row.phase = 0;
    row.index = 3;
    row.first_op = 786'432;
    row.ops = 262'144;
    row.ticks = 240'000;
    row.cycles = 1'000;
    row.pcycles = 900;
    row.instructions = 5'000;
    row.cpu_ns = 10'500;
    row.new_calls = 4;
    row.new_bytes = 256;
    row.cpu0 = 2;
    row.cpu1 = 3;
    return row;
}

class OutputTest : public ::testing::Test {
protected:
    std::string dir_ = testreplay::scratchDir("output");
};

// --------------------------
// samples.csv
// --------------------------

TEST_F(OutputTest, Sample_FirstRow_WritesTheHeaderWithTheExactColumns) {
    output::Writer writer(dir_, "run1", "main", "nvda.rpl", TICK_HZ);
    writer.sample(makeSample());

    auto rows = lines(slurp(dir_ + "/samples.csv"));

    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0], "run_id,lib,input,variant,phase,sample,first_op,ops,ticks,ns,ns_per_op,cycles,pcycles,"
            "instructions,cpu_ns,cpu0,cpu1,new_calls,new_bytes");
}

TEST_F(OutputTest, Sample_Row_HasEveryFieldInOrder) {
    output::Writer writer(dir_, "run1", "main", "nvda.rpl", TICK_HZ);
    writer.sample(makeSample());

    auto rows = lines(slurp(dir_ + "/samples.csv"));

    // 240,000 ticks at 24 MHz is 10 ms, so 10,000,000 ns over 262,144 ops
    EXPECT_EQ(rows[1], "run1,main,nvda.rpl,replay,0,3,786432,262144,240000,10000000,38.1470,1000,900,5000,10500,2,3,4,256");
}

TEST_F(OutputTest, Sample_SecondWriter_AppendsWithoutAnotherHeader) {
    {
        output::Writer first(dir_, "run1", "main", "a.rpl", TICK_HZ);
        first.sample(makeSample());
    }
    output::Writer second(dir_, "run2", "v2", "a.rpl", TICK_HZ);
    second.sample(makeSample());

    auto rows = lines(slurp(dir_ + "/samples.csv"));

    ASSERT_EQ(rows.size(), 3u);
    EXPECT_EQ(rows[2].substr(0, 8), "run2,v2,");
}

TEST_F(OutputTest, Sample_ZeroOps_DoesNotDivideByZero) {
    output::Writer writer(dir_, "run1", "main", "a.rpl", TICK_HZ);
    bench_sample row = makeSample();
    row.ops = 0;
    writer.sample(row);

    auto rows = lines(slurp(dir_ + "/samples.csv"));

    EXPECT_NE(rows[1].find(",0.0000,"), std::string::npos);
}

TEST(OutputText, CsvField_QuotesOnlyWhenNeeded) {
    EXPECT_EQ(output::csvField("plain"), "plain");
    EXPECT_EQ(output::csvField("a,b"), "\"a,b\"");
    EXPECT_EQ(output::csvField("say \"hi\""), "\"say \"\"hi\"\"\"");
}

TEST(OutputText, JsonEscape_EscapesQuotesBackslashesAndControls) {
    EXPECT_EQ(output::jsonEscape("a\"b\\c\nd"), "a\\\"b\\\\c\\nd");
    EXPECT_EQ(output::jsonEscape(std::string(1, '\x01')), "\\u0001");
}

// --------------------------
// Other files
// --------------------------

TEST_F(OutputTest, Blocks_FirstCall_WritesTheHeaderThenTheTicks) {
    output::Writer writer(dir_, "run1", "main", "a.rpl", TICK_HZ);
    std::uint32_t ticks[3] = {5, 6, 7};
    writer.blocks(ticks, 2);
    writer.blocks(ticks + 2, 1);

    std::string bytes = slurp(dir_ + "/blocks/run1.u32");

    ASSERT_EQ(bytes.size(), 16u + 3 * 4);
    EXPECT_EQ(bytes.substr(0, 8), "OBBLK001");
    std::uint32_t fields[5];
    std::memcpy(fields, bytes.data() + 8, sizeof fields);
    EXPECT_EQ(fields[0], 1'000u);
    EXPECT_EQ(fields[1], TICK_HZ);
    EXPECT_EQ(fields[2], 5u);
    EXPECT_EQ(fields[4], 7u);
}

TEST_F(OutputTest, MemoryRow_WritesTheColumnsAndOneRowPerCall) {
    output::Writer writer(dir_, "run1", "main", "a.rpl", TICK_HZ);
    writer.memoryRow(100'000, 55, 4'096, 12, {3, 300, 1, 200});
    writer.memoryRow(200'000, 66, 8'192, 14, {4, 400, 2, 300});

    auto rows = lines(slurp(dir_ + "/memory/run1.csv"));

    ASSERT_EQ(rows.size(), 3u);
    EXPECT_EQ(rows[0], "op,ticks,footprint,new_calls,new_bytes,delete_calls,live_bytes,resting");
    EXPECT_EQ(rows[1], "100000,55,4096,3,300,1,200,12");
    EXPECT_EQ(rows[2], "200000,66,8192,4,400,2,300,14");
}

TEST_F(OutputTest, Labels_AppendsTheBytesOfEveryChunk) {
    output::Writer writer(dir_, "run1", "main", "a.rpl", TICK_HZ);
    std::uint8_t first[3] = {1, 2, 3};
    std::uint8_t second[2] = {4, 5};
    writer.labels(first, 3);
    writer.labels(second, 2);

    EXPECT_EQ(slurp(dir_ + "/labels/run1.u8"), std::string("\x01\x02\x03\x04\x05", 5));
}

TEST_F(OutputTest, Latency_WritesHistogramPercentilesSlowListAndMeta) {
    std::vector<std::uint32_t> r0(2'000, 10), r1(2'000, 10);
    std::vector<std::uint8_t> kinds(2'000), allocs(2'000, 0);
    for (std::size_t i {0}; i < kinds.size(); ++i) kinds[i] = i % 2 ? BENCH_KIND_CANCEL : BENCH_KIND_ADD;
    r0[600] = 5'000;
    r1[600] = 4'000;
    allocs[600] = 1;

    latency::Analysis analysis = latency::analyse(r0.data(), r1.data(), kinds.data(), allocs.data(), r0.size());
    output::LatencyMeta meta;
    meta.overhead = 5;
    meta.stride = 64;
    meta.repeats = 2;
    meta.ops = r0.size();
    meta.truncated = true;

    output::Writer writer(dir_, "run1", "main", "a.rpl", TICK_HZ);
    writer.latency(analysis, meta, r0.data(), r1.data(), false);

    auto hist = lines(slurp(dir_ + "/latency/run1.hist.csv"));
    auto pct = lines(slurp(dir_ + "/latency/run1.pct.csv"));
    auto slow = lines(slurp(dir_ + "/latency/run1.slow.csv"));

    EXPECT_EQ(hist[0], "kind,repeat,lo,hi,count");
    EXPECT_EQ(hist[1], "0,0,10,11,999");
    EXPECT_EQ(pct[0], "kind,repeat,n,p50,p90,p99,p999,p9999,max");
    EXPECT_EQ(pct[1], "0,0,1000,10,10,10,10,5000,5000");
    EXPECT_EQ(pct.size(), 5u);
    EXPECT_EQ(slow[0], "index,kind,r0,r1,recurs,alloc");
    EXPECT_EQ(slow[2], "600,0,5000,4000,1,1");
    EXPECT_EQ(slurp(dir_ + "/latency/run1.meta.json"),
            "{\"unit\":\"cycles\",\"overhead\":5,\"stride\":64,\"repeats\":2,\"ops\":2000,\"truncated\":true}\n");
    EXPECT_FALSE(std::ifstream(dir_ + "/latency/run1.raw.u32").good());
}

TEST_F(OutputTest, Latency_RawCycles_WritesBothRepeatsBack) {
    std::vector<std::uint32_t> r0 = {1, 2, 3}, r1 = {4, 5, 6};
    std::vector<std::uint8_t> kinds = {0, 1, 2}, allocs = {0, 0, 0};
    latency::Analysis analysis = latency::analyse(r0.data(), r1.data(), kinds.data(), allocs.data(), 3);
    output::LatencyMeta meta;
    meta.ops = 3;
    meta.repeats = 2;

    output::Writer writer(dir_, "run1", "main", "a.rpl", TICK_HZ);
    writer.latency(analysis, meta, r0.data(), r1.data(), true);

    std::string bytes = slurp(dir_ + "/latency/run1.raw.u32");
    ASSERT_EQ(bytes.size(), 24u);
    std::uint32_t values[6];
    std::memcpy(values, bytes.data(), sizeof values);
    EXPECT_EQ(values[0], 1u);
    EXPECT_EQ(values[3], 4u);
    EXPECT_EQ(values[5], 6u);
}

// --------------------------
// Final line
// --------------------------

TEST(OutputFinal, FinalJson_IsOneLineWithTheStatusAndTheTotals) {
    output::Final result;
    result.code = BENCH_CHECK_FAILED;
    result.reason = "a \"quoted\" reason";
    result.lib = "v2.3.0";
    result.mode = "check";
    result.ops = 10;
    result.checksum = 18'446'744'073'709'551'615ULL;
    result.checksumOK = false;
    result.mismatches = 2;
    result.peakFootprint = 3 << 20;
    result.counts = {7, 700, 3, 100};

    std::string json = output::finalJson(result);

    EXPECT_EQ(json.find('\n'), std::string::npos);
    EXPECT_NE(json.find("\"status\":\"check_failed\",\"code\":4"), std::string::npos);
    EXPECT_NE(json.find("\"reason\":\"a \\\"quoted\\\" reason\""), std::string::npos);
    EXPECT_NE(json.find("\"checksum\":18446744073709551615,\"checksum_ok\":0,\"mismatches\":2"), std::string::npos);
    EXPECT_NE(json.find("\"peak_footprint\":3145728,\"peak_footprint_mb\":3.0"), std::string::npos);
    EXPECT_NE(json.find("\"new_calls\":7,\"new_bytes\":700,\"delete_calls\":3,\"live_bytes\":100"), std::string::npos);
}

TEST(OutputFinal, StatusName_EveryExitCode) {
    EXPECT_STREQ(output::statusName(0), "ok");
    EXPECT_STREQ(output::statusName(1), "usage");
    EXPECT_STREQ(output::statusName(2), "input");
    EXPECT_STREQ(output::statusName(3), "library");
    EXPECT_STREQ(output::statusName(5), "memory_cap");
    EXPECT_STREQ(output::statusName(6), "engine_threw");
    EXPECT_STREQ(output::statusName(10), "skipped");
}

}
