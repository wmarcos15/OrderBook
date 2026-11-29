#include "book_model.hpp"
#include "level_picker.hpp"
#include "rng.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <set>
#include <utility>
#include <vector>

namespace {

constexpr std::int32_t MID = 1'000;

// Orders joining the level at a price, with IDs that keep growing
void addOrders(bench::BookModel& model, bool sell, std::int32_t price, std::size_t count) {
    static std::uint64_t id {1};

    for (std::size_t i {0}; i < count; ++i) model.add(sell, price, 10, id++);
}

// Levels of 1, 2, 3, 5 and 8 orders on both sides
bench::BookModel mixedModel() {
    bench::BookModel model;
    std::size_t sizes[] = {1, 2, 3, 5, 8};

    for (std::int32_t i {0}; i < 5; ++i) {
        addOrders(model, false, MID - 1 - i, sizes[i]);
        addOrders(model, true, MID + 1 + i, sizes[i]);
    }
    return model;
}

// --------------------------
// Which levels
// --------------------------

TEST(LevelPicker, LevelsOfMixedSizes_PicksOnlyThoseWithinTheSizes) {
    bench::BookModel model = mixedModel();
    bench::LevelPicker picker;
    Rng rng(1);

    picker.build(model, 3, std::numeric_limits<std::size_t>::max());
    EXPECT_EQ(picker.levelCount(), 6u);
    EXPECT_EQ(picker.orderCount(), 32u);

    std::set<bench::LevelPicker::Pick> seen;
    for (int i {0}; i < 200; ++i) {
        for (const auto& [sell, price] : picker.pick(256, rng)) {
            EXPECT_GE(model.level(sell, price)->size(), 3u);
            seen.insert({sell, price});
        }
    }
    EXPECT_EQ(seen.size(), 6u);

    picker.build(model, 1, 1);
    EXPECT_EQ(picker.levelCount(), 2u);
    for (const auto& [sell, price] : picker.pick(256, rng)) EXPECT_EQ(model.level(sell, price)->size(), 1u);
}

TEST(LevelPicker, NoLevelOfTheSize_ReturnsNothing) {
    bench::BookModel model = mixedModel();
    bench::LevelPicker picker;
    Rng rng(1);

    picker.build(model, 20, 30);

    EXPECT_EQ(picker.levelCount(), 0u);
    EXPECT_EQ(picker.orderCount(), 0u);
    EXPECT_TRUE(picker.pick(256, rng).empty());
}

// --------------------------
// How many and how often
// --------------------------

TEST(LevelPicker, OnePick_NeverRepeatsALevel) {
    bench::BookModel model;
    for (std::int32_t i {0}; i < 10; ++i) addOrders(model, false, MID - i, 1 + static_cast<std::size_t>(i));

    bench::LevelPicker picker;
    Rng rng(2);
    picker.build(model, 1, 100);

    for (int i {0}; i < 1'000; ++i) {
        std::vector<bench::LevelPicker::Pick> picked = picker.pick(4, rng);
        std::set<bench::LevelPicker::Pick> distinct(picked.begin(), picked.end());

        ASSERT_EQ(picked.size(), 4u);
        EXPECT_EQ(distinct.size(), 4u);
    }
}

TEST(LevelPicker, WantAboveTheLevels_ReturnsEveryLevelOnce) {
    bench::BookModel model;
    for (std::int32_t i {0}; i < 3; ++i) addOrders(model, true, MID + i, 4);
    addOrders(model, true, MID + 10, 1);

    bench::LevelPicker picker;
    Rng rng(3);
    picker.build(model, 3, 100);

    std::vector<bench::LevelPicker::Pick> picked = picker.pick(256, rng);
    std::set<bench::LevelPicker::Pick> distinct(picked.begin(), picked.end());

    EXPECT_EQ(picked.size(), 3u);
    EXPECT_EQ(distinct.size(), 3u);
}

TEST(LevelPicker, TwoLevels_AreDrawnByTheirOrderCount) {
    bench::BookModel model;
    addOrders(model, false, MID, 30);
    addOrders(model, true, MID + 1, 10);

    bench::LevelPicker picker;
    Rng rng(1);
    picker.build(model, 1, 100);

    constexpr int DRAWS = 20'000;
    int large {0};
    for (int i {0}; i < DRAWS; ++i) {
        std::vector<bench::LevelPicker::Pick> picked = picker.pick(1, rng);

        ASSERT_EQ(picked.size(), 1u);
        if (!picked[0].first) ++large;
    }

    EXPECT_NEAR(static_cast<double>(large) / DRAWS, 0.75, 0.02);
}

TEST(LevelPicker, TwoPicksInARow_CanTakeTheSameLevels) {
    bench::BookModel model;
    addOrders(model, false, MID, 2);
    addOrders(model, true, MID + 1, 2);

    bench::LevelPicker picker;
    Rng rng(4);
    picker.build(model, 1, 100);

    EXPECT_EQ(picker.pick(2, rng).size(), 2u);
    EXPECT_EQ(picker.pick(2, rng).size(), 2u);
}

// --------------------------
// When the list is stale
// --------------------------

TEST(LevelPicker, ModelChangesShape_NoLongerMatches) {
    bench::BookModel model = mixedModel();
    bench::LevelPicker picker;
    constexpr std::size_t NO_MAX = std::numeric_limits<std::size_t>::max();

    EXPECT_FALSE(picker.matches(model, 1, NO_MAX));

    picker.build(model, 1, NO_MAX);
    EXPECT_TRUE(picker.matches(model, 1, NO_MAX));
    EXPECT_FALSE(picker.matches(model, 3, NO_MAX));

    addOrders(model, false, MID - 50, 1);
    EXPECT_FALSE(picker.matches(model, 1, NO_MAX));

    picker.build(model, 1, NO_MAX);
    EXPECT_TRUE(picker.matches(model, 1, NO_MAX));

    // The single order of the best bid level
    std::uint64_t id = (*model.level(false, MID - 1))[0].id;
    model.cancel(id);
    EXPECT_FALSE(picker.matches(model, 1, NO_MAX));
}

} // namespace
