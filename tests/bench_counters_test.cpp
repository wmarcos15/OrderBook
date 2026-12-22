#include <gtest/gtest.h>
#include <algorithm>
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

TEST_F(BenchCountersTest, PageThinningToTheThreshold_CountsAMove) {
    // IDs 1 to 4'095 fill the first page, and 4'096 opens the next
    for (Price i {0}; i < 4'096; ++i) buy(5'000);
    for (OrderID id {1}; id <= 4'062; ++id) book_.cancelOrder(id);
    EXPECT_EQ(benchCounters.tableMoves, 0u);

    // 32 orders are left, the threshold
    book_.cancelOrder(4'063);

    EXPECT_EQ(benchCounters.tableMoves, 1u);
    EXPECT_EQ(benchCounters.tablePagesFreed, 0u);
}

TEST_F(BenchCountersTest, PageThinWhenTheNextOpens_CountsAMove) {
    // IDs 1 to 4'095 fill the first page, and all but the first 32 leave while it is the newest
    for (OrderID id {1}; id <= 4'095; ++id) {
        buy(5'000);
        if (id > 32) book_.cancelOrder(id);
    }
    ASSERT_EQ(benchCounters.tableMoves, 0u);

    buy(5'000);

    EXPECT_EQ(benchCounters.tableMoves, 1u);
    EXPECT_NE(book_.getOrder(32), nullptr);
}

TEST_F(BenchCountersTest, CancelOfAMovedOrder_CountsAnOverflowHit) {
    for (Price i {0}; i < 4'096; ++i) buy(5'000);
    for (OrderID id {1}; id <= 4'063; ++id) book_.cancelOrder(id);
    EXPECT_EQ(benchCounters.overflowHits, 0u);

    book_.cancelOrder(4'064);

    EXPECT_EQ(benchCounters.overflowHits, 1u);
}

TEST_F(BenchCountersTest, LongRunWithAWindowOfOrders_PagesNotFreedStayBounded) {
    constexpr OrderID WINDOW = 3'000;
    constexpr OrderID LAST = 60'000;
    // The window spans at most 2 pages, the newest among them, and up to 4 pages are spare
    constexpr std::uint64_t MAX_PAGES = 6;
    std::uint64_t highest {0};

    for (OrderID id {1}; id <= LAST; ++id) {
        buy(5'000);
        if (id > WINDOW) book_.cancelOrder(id - WINDOW);
        highest = std::max(highest, benchCounters.tablePages - benchCounters.tablePagesFreed);
    }

    EXPECT_LE(highest, MAX_PAGES);
}
