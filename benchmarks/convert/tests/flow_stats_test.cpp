#include "flow_stats.hpp"

#include <gtest/gtest.h>

#include <string>

using convert::BookState;
using convert::FlowStats;
using convert::Removal;

namespace {

BookState stateOf(std::int32_t bid, std::int32_t ask, std::uint32_t restingBid = 1, std::uint32_t restingAsk = 1,
        std::uint32_t levelsBid = 1, std::uint32_t levelsAsk = 1) {
    BookState state;
    state.bestBid = bid;
    state.bestAsk = ask;
    state.restingBid = restingBid;
    state.restingAsk = restingAsk;
    state.levelsBid = levelsBid;
    state.levelsAsk = levelsAsk;
    return state;
}

}

TEST(FlowStats, DistanceBucket_PowersOfTwo_AreLog2Buckets) {
    EXPECT_EQ(FlowStats::distanceBucket(0), 0u);
    EXPECT_EQ(FlowStats::distanceBucket(1), 1u);
    EXPECT_EQ(FlowStats::distanceBucket(2), 2u);
    EXPECT_EQ(FlowStats::distanceBucket(3), 2u);
    EXPECT_EQ(FlowStats::distanceBucket(4), 3u);
    EXPECT_EQ(FlowStats::distanceBucket(1u << 19), 20u);
    EXPECT_EQ(FlowStats::distanceBucket(1u << 20), 21u);
    EXPECT_EQ(FlowStats::distanceBucket(1u << 30), 21u);
}

TEST(FlowStats, GroupBucket_Sizes_AreOneTwoThreeToFourFiveToEightAndNineUp) {
    EXPECT_EQ(FlowStats::groupBucket(1), 0u);
    EXPECT_EQ(FlowStats::groupBucket(2), 1u);
    EXPECT_EQ(FlowStats::groupBucket(3), 2u);
    EXPECT_EQ(FlowStats::groupBucket(4), 2u);
    EXPECT_EQ(FlowStats::groupBucket(5), 3u);
    EXPECT_EQ(FlowStats::groupBucket(8), 3u);
    EXPECT_EQ(FlowStats::groupBucket(9), 4u);
    EXPECT_EQ(FlowStats::groupBucket(500), 4u);
}

TEST(FlowStats, SpreadBucket_Ticks_AreTheSixRanges) {
    EXPECT_EQ(FlowStats::spreadBucket(1), 0u);
    EXPECT_EQ(FlowStats::spreadBucket(2), 1u);
    EXPECT_EQ(FlowStats::spreadBucket(3), 2u);
    EXPECT_EQ(FlowStats::spreadBucket(4), 2u);
    EXPECT_EQ(FlowStats::spreadBucket(5), 3u);
    EXPECT_EQ(FlowStats::spreadBucket(10), 3u);
    EXPECT_EQ(FlowStats::spreadBucket(11), 4u);
    EXPECT_EQ(FlowStats::spreadBucket(64), 4u);
    EXPECT_EQ(FlowStats::spreadBucket(65), 5u);
}

TEST(FlowStats, Add_DistancesFromTheOwnBest_CountsBucketsAndImproves) {
    FlowStats stats(1);

    stats.add(false, 100, 100, true);   // at the best
    stats.add(false, 99, 100, false);   // one tick away
    stats.add(false, 96, 100, false);   // four ticks away
    stats.add(false, 101, 100, false);  // improves a bid
    stats.add(true, 105, 105, true);    // at the best
    stats.add(true, 108, 105, false);   // three ticks away
    stats.add(true, 104, 105, false);   // improves an ask
    stats.add(true, 110, 0, false);     // nothing on the side

    EXPECT_EQ(stats.addDistance()[0], 2u);
    EXPECT_EQ(stats.addDistance()[1], 1u);
    EXPECT_EQ(stats.addDistance()[2], 1u);
    EXPECT_EQ(stats.addDistance()[3], 1u);
    EXPECT_EQ(stats.addImproves(), 2u);
    EXPECT_EQ(stats.addNoBest(), 1u);
    EXPECT_EQ(stats.addJoins(), 2u);
    EXPECT_EQ(stats.addCreates(), 6u);
}

TEST(FlowStats, Remove_EachKind_CountsEmptiesAndKeepsApart) {
    FlowStats stats(1);

    stats.remove(Removal::cancel, false, 99, 100, true);
    stats.remove(Removal::cancel, false, 100, 100, false);
    stats.remove(Removal::cancel, true, 110, 105, false);
    stats.remove(Removal::fill, true, 105, 105, true);
    stats.remove(Removal::fill, true, 105, 105, false);
    stats.remove(Removal::modifyAway, false, 98, 100, false);

    EXPECT_EQ(stats.removalsEmptying(Removal::cancel), 1u);
    EXPECT_EQ(stats.removalsKeeping(Removal::cancel), 2u);
    EXPECT_EQ(stats.removalsEmptying(Removal::fill), 1u);
    EXPECT_EQ(stats.removalsKeeping(Removal::fill), 1u);
    EXPECT_EQ(stats.removalsEmptying(Removal::modifyAway), 0u);
    EXPECT_EQ(stats.removalsKeeping(Removal::modifyAway), 1u);
}

TEST(FlowStats, Remove_Distance_CountsCancelsAndModifiesButNotFills) {
    FlowStats stats(1);

    stats.remove(Removal::cancel, false, 99, 100, true);       // 1
    stats.remove(Removal::cancel, true, 110, 105, false);      // 5
    stats.remove(Removal::modifyAway, false, 100, 100, false); // 0
    stats.remove(Removal::fill, true, 105, 105, true);         // not counted

    EXPECT_EQ(stats.cancelDistance()[0], 1u);
    EXPECT_EQ(stats.cancelDistance()[1], 1u);
    EXPECT_EQ(stats.cancelDistance()[3], 1u);
    std::uint64_t total {0};
    for (std::uint64_t count : stats.cancelDistance()) total += count;
    EXPECT_EQ(total, 3u);
}

TEST(FlowStats, Group_LevelsAndOrders_GoToTheirBuckets) {
    FlowStats stats(1);

    stats.group(1, 1);
    stats.group(2, 4);
    stats.group(9, 12);
    stats.group(0, 0);

    EXPECT_EQ(stats.groupLevels()[0], 1u);
    EXPECT_EQ(stats.groupLevels()[1], 1u);
    EXPECT_EQ(stats.groupLevels()[4], 1u);
    EXPECT_EQ(stats.groupOrders()[0], 1u);
    EXPECT_EQ(stats.groupOrders()[2], 1u);
    EXPECT_EQ(stats.groupOrders()[4], 1u);
}

TEST(FlowStats, Message_BestMovesAndSpreads_AreCounted) {
    FlowStats stats(1);
    stats.start(0, stateOf(100, 102));

    stats.message(0, stateOf(100, 102)); // nothing moved, spread 2
    stats.message(0, stateOf(101, 102)); // bid up 1, spread 1
    stats.message(0, stateOf(101, 106)); // ask up 4, spread 5
    stats.message(0, stateOf(90, 106));  // bid down 11, spread 16
    stats.message(0, stateOf(0, 106));   // the bid side empties: no move, no spread
    stats.message(0, stateOf(95, 106));  // from empty: no move, spread 11
    stats.message(0, stateOf(95, 95));   // locked, ask down 11

    EXPECT_EQ(stats.bestChange()[1], 1u);  // 1
    EXPECT_EQ(stats.bestChange()[3], 1u);  // 4
    EXPECT_EQ(stats.bestChange()[4], 2u);  // 11 and 11
    EXPECT_EQ(stats.spread()[0], 1u);      // 1
    EXPECT_EQ(stats.spread()[1], 1u);      // 2
    EXPECT_EQ(stats.spread()[3], 1u);      // 5
    EXPECT_EQ(stats.spread()[4], 2u);      // 11 and 16
    EXPECT_EQ(stats.spreadLockedOrCrossed(), 1u);
}

TEST(FlowStats, Message_WindowOfOneThousand_RecordsTheRangeOfTheBest) {
    FlowStats stats(1);
    stats.start(0, stateOf(100, 102));

    // The bid reaches 107 once and the ask 102 and 130, and the window ends on the 1,000th message
    for (int i {0}; i < 1'000; ++i) {
        std::int32_t bid = (i == 500) ? 107 : 100;
        std::int32_t ask = (i == 700) ? 130 : 102;
        stats.message(0, stateOf(bid, ask));
    }
    // A second window with a bid range of 3
    for (int i {0}; i < 1'000; ++i)
        stats.message(0, stateOf(100 + (i == 10 ? 3 : 0), 200));
    // And a third that does not end
    for (int i {0}; i < 999; ++i) stats.message(0, stateOf(100, 102));

    ASSERT_EQ(stats.ranges(0).size(), 2u);
    EXPECT_EQ(stats.ranges(0)[0], 28u);
    EXPECT_EQ(stats.ranges(0)[1], 3u);
    EXPECT_EQ(stats.ranges(1).size(), 0u);
}

TEST(FlowStats, Message_WindowsOfSeveralBooks_AreKeptPerBook) {
    FlowStats stats(2);
    stats.start(0, stateOf(100, 102));
    stats.start(1, stateOf(500, 502));

    // The books alternate: if the windows were shared the ranges would be about 400
    for (int i {0}; i < 2'000; ++i) {
        stats.message(0, stateOf(100, 102));
        stats.message(1, stateOf(500, 502));
    }

    ASSERT_EQ(stats.ranges(0).size(), 4u);
    for (std::uint32_t range : stats.ranges(0)) EXPECT_EQ(range, 0u);
}

TEST(FlowStats, Percentile_NearestRank_PicksTheValues) {
    std::vector<std::uint32_t> values;
    for (std::uint32_t i {1}; i <= 100; ++i) values.push_back(101 - i);

    EXPECT_EQ(FlowStats::percentile(values, 0.5), 50u);
    EXPECT_EQ(FlowStats::percentile(values, 0.9), 90u);
    EXPECT_EQ(FlowStats::percentile(values, 0.99), 99u);
    EXPECT_EQ(FlowStats::percentile({}, 0.5), 0u);
    EXPECT_EQ(FlowStats::percentile({7}, 0.99), 7u);
}

TEST(FlowStats, Message_EveryHundredThousand_TakesASampleOfTheSize) {
    FlowStats stats(1);
    stats.start(0, stateOf(100, 102));

    for (int i {1}; i <= 250'000; ++i) {
        std::uint32_t scale = (i < 100'000) ? 1 : (i < 200'000 ? 2 : 3);
        stats.message(0, stateOf(100, 102, 10 * scale, 20 * scale, 3 * scale, 4 * scale));
    }

    // Samples at messages 100,000 and 200,000
    ASSERT_EQ(stats.samples(0).size(), 2u);
    EXPECT_EQ(stats.samples(0)[0], 20u);
    EXPECT_EQ(stats.samples(0)[1], 30u);
    EXPECT_EQ(stats.samples(1)[1], 60u);
    EXPECT_EQ(stats.samples(2)[0], 6u);
    EXPECT_EQ(stats.samples(3)[1], 12u);
}

TEST(FlowStats, ToJson_AfterSomeEvents_HasTheCountsAndSummaries) {
    FlowStats stats(1);
    stats.start(0, stateOf(100, 102));
    stats.add(false, 99, 100, false);
    stats.message(0, stateOf(100, 102));

    std::string json = stats.toJson();

    EXPECT_NE(json.find("\"add_distance\":[0,1,0"), std::string::npos);
    EXPECT_NE(json.find("\"adds_create_level\":1,\"adds_join_level\":0"), std::string::npos);
    EXPECT_NE(json.find("\"spread\":[0,1,0,0,0,0]"), std::string::npos);
    EXPECT_NE(json.find("\"best_range\":{\"1000\":{\"windows\":0,\"p50\":0"), std::string::npos);
}
