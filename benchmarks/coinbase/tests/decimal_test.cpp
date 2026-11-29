#include "decimal.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <random>

using convert::parsePriceCents;
using convert::parseSatoshis;

namespace {

// Units of 100 satoshis, 1 microbitcoin
std::uint32_t unitsOf(std::uint64_t satoshis, std::uint64_t unit = 100) {return convert::unitsOf(satoshis, unit);}

}

// --------------------------
// Prices
// --------------------------

TEST(Decimal_Price, Parse_TwoDecimals_GivesCents) {
    EXPECT_EQ(parsePriceCents("77374.15"), 7'737'415u);
}

TEST(Decimal_Price, Parse_OneDecimal_IsPaddedWithZero) {
    EXPECT_EQ(parsePriceCents("77320.4"), 7'732'040u);
}

TEST(Decimal_Price, Parse_NoDecimals_GivesWholeDollars) {
    EXPECT_EQ(parsePriceCents("123816365"), 12'381'636'500u);
}

TEST(Decimal_Price, Parse_MoreThanTwoDecimals_IsAnError) {
    EXPECT_FALSE(parsePriceCents("77374.155"));
    EXPECT_FALSE(parsePriceCents("0.001"));
}

TEST(Decimal_Price, Parse_ExtraZeroDecimals_StaysExact) {
    EXPECT_EQ(parsePriceCents("77374.150"), 7'737'415u);
}

TEST(Decimal_Price, Parse_NotANumber_IsAnError) {
    EXPECT_FALSE(parsePriceCents(""));
    EXPECT_FALSE(parsePriceCents("."));
    EXPECT_FALSE(parsePriceCents(".5"));
    EXPECT_FALSE(parsePriceCents("5."));
    EXPECT_FALSE(parsePriceCents("-1.00"));
    EXPECT_FALSE(parsePriceCents("1e5"));
    EXPECT_FALSE(parsePriceCents("1.0x"));
    EXPECT_FALSE(parsePriceCents("1 .0"));
}

TEST(Decimal_Price, Parse_TooManyDigits_IsAnErrorNotAWrap) {
    EXPECT_FALSE(parsePriceCents("99999999999999999999"));
    EXPECT_EQ(parsePriceCents("0.00"), 0u);
}

// --------------------------
// Sizes
// --------------------------

TEST(Decimal_Size, Parse_EightDecimals_GivesSatoshis) {
    EXPECT_EQ(parseSatoshis("0.00064559"), 64'559u);
    EXPECT_EQ(parseSatoshis("0.00000001"), 1u);
    EXPECT_EQ(parseSatoshis("3167144"), 316'714'400'000'000u);
    EXPECT_EQ(parseSatoshis("0"), 0u);
}

TEST(Decimal_Size, Parse_NineDecimals_IsAnError) {
    EXPECT_FALSE(parseSatoshis("0.000000011"));
}

TEST(Decimal_Size, UnitsOf_SmallSize_RoundsUp) {
    EXPECT_EQ(unitsOf(64'559), 646u);
    EXPECT_EQ(unitsOf(1), 1u);
    EXPECT_EQ(unitsOf(100), 1u);
    EXPECT_EQ(unitsOf(101), 2u);
}

TEST(Decimal_Size, UnitsOf_Zero_IsZero) {
    EXPECT_EQ(unitsOf(0), 0u);
}

TEST(Decimal_Size, UnitsOf_HugeSize_ClipsToTheLargestQuantity) {
    // 4,947 BTC is 4.9e9 units
    EXPECT_EQ(unitsOf(*parseSatoshis("4947")), UINT32_MAX);
    EXPECT_EQ(unitsOf(*parseSatoshis("3167144")), UINT32_MAX);
}

TEST(Decimal_Size, UnitsOf_JustBelowTheClip_IsExact) {
    std::uint64_t sat = std::uint64_t {UINT32_MAX} * 100;
    EXPECT_EQ(unitsOf(sat), UINT32_MAX);
    EXPECT_EQ(unitsOf(sat - 99), UINT32_MAX);
    EXPECT_EQ(unitsOf(sat - 100), UINT32_MAX - 1);
}

TEST(Decimal_Size, UnitsOf_ChainOfFills_DecrementsAddUpToTheStart) {
    std::mt19937_64 random(7);
    std::uint64_t start = 123'456'789;
    std::uint64_t remaining = start;
    std::uint64_t sum {0};

    while (remaining > 0) {
        std::uint64_t taken = std::min<std::uint64_t>(remaining, 1 + random() % 3'000'000);
        std::uint32_t before = unitsOf(remaining);
        remaining -= taken;
        sum += before - unitsOf(remaining);
    }

    EXPECT_EQ(sum, unitsOf(start));
}

TEST(Decimal_Size, UnitsOf_ClippedOrderFilledInSmallPieces_DecrementsStayZeroUntilItDropsBelow) {
    std::uint64_t remaining = *parseSatoshis("5000");
    std::uint32_t before = unitsOf(remaining);

    remaining -= *parseSatoshis("1");
    EXPECT_EQ(before - unitsOf(remaining), 0u);
}

TEST(Decimal_Size, UnitsOf_UnitOfOneSatoshi_IsTheSizeUpToTheClip) {
    EXPECT_EQ(unitsOf(64'559, 1), 64'559u);
    EXPECT_EQ(unitsOf(1, 1), 1u);
    EXPECT_EQ(unitsOf(0, 1), 0u);
    EXPECT_EQ(unitsOf(std::uint64_t {UINT32_MAX}, 1), UINT32_MAX);
    EXPECT_EQ(unitsOf(std::uint64_t {UINT32_MAX} + 1, 1), UINT32_MAX);
}

TEST(Decimal_Size, UnitsOf_UnitOfOneSatoshi_FillsOf1To63SatoshisAreNotDust) {
    EXPECT_EQ(unitsOf(100'000'000, 1) - unitsOf(100'000'000 - 37, 1), 37u);
}
