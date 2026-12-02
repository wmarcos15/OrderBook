#include <gtest/gtest.h>
#include <cstdint>
#include "orderbook/detail/bench_counters.hpp"
#include "orderbook/orderbook.hpp"
#include "orderbook/types.hpp"

using namespace orderbook;
using orderbook::detail::benchCounters;
using orderbook::detail::BenchCounters;

constexpr OwnerID OWNER = 1;
constexpr std::size_t WINDOW = 64;

class BenchCountersTest : public ::testing::Test {
protected:
    OrderBook book_ {BookConfig {.tickSize = 1, .minPrice = 1, .maxPrice = 10'000, .windowSize = WINDOW}};

    void SetUp() override {
        benchCounters = BenchCounters {};
    }

    void buy(Price price) {
        book_.addOrder(OWNER, OrderType::GTC, Side::buy, price, 1);
    }

    void sell(Price price) {
        book_.addOrder(OWNER, OrderType::GTC, Side::sell, price, 1);
    }
};

// --------------------------
// Counters
// --------------------------
TEST_F(BenchCountersTest, FarOrder_CountsAMapLevel) {
    buy(5'000);
    benchCounters = BenchCounters {};

    buy(100);

    EXPECT_EQ(benchCounters.mapLevels, 1u);
    EXPECT_EQ(benchCounters.nodeChunks, 1u);
    EXPECT_EQ(benchCounters.windowMoves, 0u);
}

TEST_F(BenchCountersTest, FarOrderAtAnExistingMapLevel_DoesNotCountAgain) {
    buy(5'000);
    buy(100);
    benchCounters = BenchCounters {};

    buy(100);

    EXPECT_EQ(benchCounters.mapLevels, 0u);
}

TEST_F(BenchCountersTest, NewBestPastTheEdge_CountsAMoveAndTheLevelsCarried) {
    buy(5'000);
    benchCounters = BenchCounters {};

    // The window is recentred on 5'040, so the level at 5'000 leaves
    buy(5'040);

    EXPECT_EQ(benchCounters.windowMoves, 1u);
    EXPECT_EQ(benchCounters.levelsMoved, 1u);
}

TEST_F(BenchCountersTest, WindowMoveTowardsAMapLevel_CountsTheLevelThatEnters) {
    buy(5'040);
    sell(5'500);
    sell(5'300);
    benchCounters = BenchCounters {};

    // The window comes down to 5'038, and the bid at 5'040 enters it
    sell(5'100);

    EXPECT_EQ(benchCounters.windowMoves, 1u);
    EXPECT_EQ(benchCounters.levelsMoved, 1u);
}

TEST_F(BenchCountersTest, OrdersBeyondAChunk_CountPoolChunks) {
    for (Price i {0}; i < 4'096; ++i) buy(5'000);
    EXPECT_EQ(benchCounters.poolChunks, 1u);

    buy(5'000);

    EXPECT_EQ(benchCounters.poolChunks, 2u);
}

TEST_F(BenchCountersTest, IDInANewPage_CountsATablePage) {
    // IDs start at 1, so the first page takes up to 4'095
    for (Price i {0}; i < 4'095; ++i) buy(5'000);
    EXPECT_EQ(benchCounters.tablePages, 1u);

    buy(5'000);

    EXPECT_EQ(benchCounters.tablePages, 2u);
}
