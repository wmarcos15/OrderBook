#include "latency_stats.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <numeric>
#include <random>

namespace {

// Two kinds of 1,000 ops each, every latency 10 except the spikes set by the tests
class AnalysisTest : public ::testing::Test {
protected:
    static constexpr std::size_t N = 2'000;

    std::vector<std::uint32_t> r0_ = std::vector<std::uint32_t>(N, 10);
    std::vector<std::uint32_t> r1_ = std::vector<std::uint32_t>(N, 10);
    std::vector<std::uint8_t> kinds_ = std::vector<std::uint8_t>(N);
    std::vector<std::uint8_t> allocs_ = std::vector<std::uint8_t>(N, 0);

    void SetUp() override {
        for (std::size_t i {0}; i < N; ++i)
            kinds_[i] = (i % 2 == 0) ? BENCH_KIND_ADD : BENCH_KIND_CANCEL;
    }
};

// --------------------------
// Buckets
// --------------------------

TEST(LatencyBuckets, BucketOf_SmallValues_HaveABucketEach) {
    for (std::uint32_t value {0}; value < 8; ++value)
        EXPECT_EQ(latency::bucketOf(value), value);
}

TEST(LatencyBuckets, BucketOf_EightSubBucketsPerPowerOfTwo) {
    EXPECT_EQ(latency::bucketOf(8), 8u);
    EXPECT_EQ(latency::bucketOf(15), 15u);
    EXPECT_EQ(latency::bucketOf(16), 16u);
    EXPECT_EQ(latency::bucketOf(17), 16u);
    EXPECT_EQ(latency::bucketOf(18), 17u);
    EXPECT_EQ(latency::bucketOf(1'000), latency::bucketOf(1'001));
    EXPECT_EQ(latency::bucketOf(UINT32_MAX), latency::BUCKETS - 1);
}

TEST(LatencyBuckets, Bounds_ContainTheirOwnValuesAndTouchTheNextBucket) {
    for (std::size_t bucket {0}; bucket + 1 < latency::BUCKETS; ++bucket) {
        EXPECT_EQ(latency::bucketOf(latency::bucketLow(bucket)), bucket);
        EXPECT_EQ(latency::bucketOf(latency::bucketHigh(bucket) - 1), bucket);
        EXPECT_EQ(latency::bucketHigh(bucket), latency::bucketLow(bucket + 1));
    }
}

TEST(LatencyBuckets, Bounds_Examples) {
    EXPECT_EQ(latency::bucketLow(16), 16u);
    EXPECT_EQ(latency::bucketHigh(16), 18u);
    EXPECT_EQ(latency::bucketLow(5), 5u);
    EXPECT_EQ(latency::bucketHigh(5), 6u);
}

// --------------------------
// Percentiles
// --------------------------

TEST(LatencyPercentiles, PercentilesOf_OneToThousandShuffled_AreTheNearestRanks) {
    std::vector<std::uint32_t> values(1'000);
    std::iota(values.begin(), values.end(), 1);
    std::shuffle(values.begin(), values.end(), std::mt19937_64 {7});

    latency::Percentiles p = latency::percentilesOf(values);

    EXPECT_EQ(p.n, 1'000u);
    EXPECT_EQ(p.p50, 500u);
    EXPECT_EQ(p.p90, 900u);
    EXPECT_EQ(p.p99, 990u);
    EXPECT_EQ(p.p999, 999u);
    EXPECT_EQ(p.p9999, 1'000u);
    EXPECT_EQ(p.max, 1'000u);
}

TEST(LatencyPercentiles, PercentilesOf_OneValue_IsEveryPercentile) {
    std::vector<std::uint32_t> values = {42};

    latency::Percentiles p = latency::percentilesOf(values);

    EXPECT_EQ(p.p50, 42u);
    EXPECT_EQ(p.p9999, 42u);
    EXPECT_EQ(p.max, 42u);
}

TEST(LatencyPercentiles, PercentilesOf_Empty_IsZero) {
    std::vector<std::uint32_t> values;

    latency::Percentiles p = latency::percentilesOf(values);

    EXPECT_EQ(p.n, 0u);
    EXPECT_EQ(p.max, 0u);
}

// --------------------------
// Analysis
// --------------------------

TEST_F(AnalysisTest, Analyse_CountsEveryOpInItsKindAndBucket) {
    latency::Analysis analysis = latency::analyse(r0_.data(), r1_.data(), kinds_.data(), allocs_.data(), N);

    std::size_t bucket = latency::bucketOf(10);
    EXPECT_EQ(analysis.hist[BENCH_KIND_ADD][0][bucket], 1'000u);
    EXPECT_EQ(analysis.hist[BENCH_KIND_CANCEL][1][bucket], 1'000u);
    EXPECT_EQ(analysis.hist[BENCH_KIND_IOC][0][bucket], 0u);
    EXPECT_EQ(analysis.pct[BENCH_KIND_ADD][0].n, 1'000u);
    EXPECT_EQ(analysis.pct[BENCH_KIND_ADD][0].p50, 10u);
    EXPECT_EQ(analysis.pct[BENCH_KIND_IOC][0].n, 0u);
}

TEST_F(AnalysisTest, Analyse_SlowList_HoldsTheSlowestPerKindInEitherRepeat) {
    r0_[600] = 5'000;
    r1_[600] = 4'000;
    r0_[1'301] = 3'000;
    r1_[7] = 9'000;
    allocs_[600] = 1;

    latency::Analysis analysis = latency::analyse(r0_.data(), r1_.data(), kinds_.data(), allocs_.data(), N);

    ASSERT_EQ(analysis.slow.size(), 3u);
    EXPECT_EQ(analysis.slow[0].index, 7u);
    EXPECT_EQ(analysis.slow[1].index, 600u);
    EXPECT_EQ(analysis.slow[2].index, 1'301u);
    EXPECT_EQ(analysis.slow[0].kind, BENCH_KIND_CANCEL);
    EXPECT_EQ(analysis.slow[1].kind, BENCH_KIND_ADD);
    EXPECT_EQ(analysis.slow[1].r0, 5'000u);
    EXPECT_EQ(analysis.slow[1].r1, 4'000u);
    EXPECT_TRUE(analysis.slow[1].alloc);
    EXPECT_FALSE(analysis.slow[0].alloc);
}

TEST_F(AnalysisTest, Analyse_Recurs_OnlyWhenAboveTheP999InBothRepeats) {
    r0_[600] = 5'000;
    r1_[600] = 4'000;
    r0_[1'301] = 3'000;
    r1_[7] = 9'000;

    latency::Analysis analysis = latency::analyse(r0_.data(), r1_.data(), kinds_.data(), allocs_.data(), N);

    ASSERT_EQ(analysis.slow.size(), 3u);
    EXPECT_FALSE(analysis.slow[0].recurs);
    EXPECT_TRUE(analysis.slow[1].recurs);
    EXPECT_FALSE(analysis.slow[2].recurs);
}

TEST_F(AnalysisTest, Analyse_SmallKind_StillListsOneSlowOp) {
    kinds_[3] = BENCH_KIND_IOC;
    r0_[3] = 77;
    r1_[3] = 70;

    latency::Analysis analysis = latency::analyse(r0_.data(), r1_.data(), kinds_.data(), allocs_.data(), N);

    bool found = std::any_of(analysis.slow.begin(), analysis.slow.end(),
            [](const latency::SlowOp& op) {return op.index == 3 && op.kind == BENCH_KIND_IOC;});
    EXPECT_TRUE(found);
}

TEST_F(AnalysisTest, Analyse_OneRepeat_HasNoSecondRepeatAndNoRecurrence) {
    r0_[600] = 5'000;

    latency::Analysis analysis = latency::analyse(r0_.data(), nullptr, kinds_.data(), allocs_.data(), N);

    EXPECT_EQ(analysis.repeats, 1u);
    EXPECT_EQ(analysis.pct[BENCH_KIND_ADD][1].n, 0u);
    ASSERT_EQ(analysis.slow.size(), 2u);
    EXPECT_EQ(analysis.slow[1].index, 600u);
    EXPECT_FALSE(analysis.slow[1].recurs);
}

TEST_F(AnalysisTest, Analyse_UnknownKind_IsIgnored) {
    kinds_[5] = 200;

    latency::Analysis analysis = latency::analyse(r0_.data(), r1_.data(), kinds_.data(), allocs_.data(), N);

    EXPECT_EQ(analysis.pct[BENCH_KIND_CANCEL][0].n, 999u);
}

}
