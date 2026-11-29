#include "alias.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <stdexcept>
#include <vector>

namespace {

// Every (bucket, r) pair, counting the outcome each one gives
std::vector<std::uint64_t> enumerate(const AliasTable& table, std::size_t outcomes) {
    std::vector<std::uint64_t> seen(outcomes, 0);
    for (std::size_t i {0}; i < table.size(); ++i)
        for (std::uint64_t r {0}; r < table.total(); ++r) ++seen[table.pick(i, r)];
    return seen;
}

}

TEST(Alias, Pick_CountsOneTwoThreeFour_EveryOutcomeAppearsNTimesItsCount) {
    const std::vector<std::uint64_t> counts {1, 2, 3, 4};
    AliasTable table(counts);

    auto seen = enumerate(table, counts.size());

    for (std::size_t k {0}; k < counts.size(); ++k) EXPECT_EQ(seen[k], counts.size() * counts[k]);
}

TEST(Alias, Pick_ZeroCountInTheMiddle_IsNeverDrawn) {
    const std::vector<std::uint64_t> counts {5, 0, 2, 0, 1};
    AliasTable table(counts);

    auto seen = enumerate(table, counts.size());

    EXPECT_EQ(seen[1], 0u);
    EXPECT_EQ(seen[3], 0u);
    for (std::size_t k {0}; k < counts.size(); ++k) EXPECT_EQ(seen[k], counts.size() * counts[k]);
}

TEST(Alias, Pick_UnevenCounts_StillExact) {
    const std::vector<std::uint64_t> counts {100, 1, 1, 7, 0, 33};
    AliasTable table(counts);

    auto seen = enumerate(table, counts.size());

    for (std::size_t k {0}; k < counts.size(); ++k) EXPECT_EQ(seen[k], counts.size() * counts[k]);
}

TEST(Alias, Sample_SingleBucket_AlwaysZero) {
    AliasTable table({42});
    Rng rng(1);

    for (int i {0}; i < 1'000; ++i) EXPECT_EQ(table.sample(rng), 0u);
}

TEST(Alias, Sample_ZeroCount_NeverDrawn) {
    AliasTable table({3, 0, 3});
    Rng rng(1);

    for (int i {0}; i < 10'000; ++i) EXPECT_NE(table.sample(rng), 1u);
}

TEST(Alias, Sample_Weighted_FollowsTheCounts) {
    AliasTable table({1, 3});
    Rng rng(2);
    int seen[2] {};

    for (int i {0}; i < 40'000; ++i) ++seen[table.sample(rng)];

    EXPECT_GT(seen[1], 29'000);
    EXPECT_LT(seen[1], 31'000);
}

TEST(Alias, Constructor_EmptyOrAllZero_Throws) {
    EXPECT_THROW(AliasTable(std::vector<std::uint64_t> {}), std::invalid_argument);
    EXPECT_THROW(AliasTable({0, 0}), std::invalid_argument);
}
