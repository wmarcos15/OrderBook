#include "rng.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <random>

// The first five outputs for seed 42 and the Lemire and double values below were pinned from
// this implementation's own run. Only the 10,000th output is from the C++ standard.

TEST(Rng, Engine_DefaultSeed10000thOutput_MatchesStandard) {
    Rng rng;
    std::uint64_t value {0};
    for (int i {0}; i < 10'000; ++i) value = rng.next();

    EXPECT_EQ(value, 9981545732273789042ULL);
}

TEST(Rng, Engine_Seed42_FirstFiveOutputsPinned) {
    Rng rng(42);

    EXPECT_EQ(rng.next(), 13930160852258120406ULL);
    EXPECT_EQ(rng.next(), 11788048577503494824ULL);
    EXPECT_EQ(rng.next(), 13874630024467741450ULL);
    EXPECT_EQ(rng.next(), 2513787319205155662ULL);
    EXPECT_EQ(rng.next(), 16662371453428439381ULL);
}

TEST(Rng, Below_OfOne_IsAlwaysZero) {
    Rng rng(7);

    for (int i {0}; i < 100; ++i) EXPECT_EQ(rng.below(1), 0u);
}

TEST(Rng, Below_Ten_PinnedValues) {
    Rng rng(7);

    EXPECT_EQ(rng.below(10), 7u);
    EXPECT_EQ(rng.below(10), 9u);
    EXPECT_EQ(rng.below(10), 1u);
}

TEST(Rng, Below_Thousand_PinnedValues) {
    Rng rng(7);

    EXPECT_EQ(rng.below(1000), 754u);
    EXPECT_EQ(rng.below(1000), 949u);
    EXPECT_EQ(rng.below(1000), 117u);
}

TEST(Rng, Below_LargeRange_PinnedValues) {
    Rng rng(7);
    const std::uint64_t n = (1ULL << 40) + 3;

    EXPECT_EQ(rng.below(n), 829455413741ULL);
    EXPECT_EQ(rng.below(n), 1043767710845ULL);
    EXPECT_EQ(rng.below(n), 129098367264ULL);
}

TEST(Rng, Below_AnyRange_StaysBelowTheLimit) {
    Rng rng(99);

    for (std::uint64_t n : {1ULL, 2ULL, 10ULL, 1000ULL, (1ULL << 40) + 3, ~0ULL})
        for (int i {0}; i < 10'000; ++i) EXPECT_LT(rng.below(n), n);
}

TEST(Rng, Below_SmallRange_HitsEveryValueAboutEvenly) {
    Rng rng(5);
    int seen[6] {};

    for (int i {0}; i < 60'000; ++i) ++seen[rng.below(6)];

    for (int count : seen) {
        EXPECT_GT(count, 9'000);
        EXPECT_LT(count, 11'000);
    }
}

TEST(Rng, Uniform_Seed7_PinnedValues) {
    Rng rng(7);

    EXPECT_DOUBLE_EQ(rng.uniform(), 0.75438530415285798);
    EXPECT_DOUBLE_EQ(rng.uniform(), 0.94930120289264419);
    EXPECT_DOUBLE_EQ(rng.uniform(), 0.11741428103451801);
}

TEST(Rng, Uniform_ManyDraws_StayInHalfOpenUnitInterval) {
    Rng rng(3);

    for (int i {0}; i < 100'000; ++i) {
        double value = rng.uniform();
        EXPECT_GE(value, 0.0);
        EXPECT_LT(value, 1.0);
    }
}
