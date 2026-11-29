#include "book_model.hpp"
#include "rng.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace {

constexpr std::int32_t PRICE = 1'000;

// Position of an order in its level, by walking the level
std::size_t linearIndex(const bench::BookModel& model, bool sell, std::int32_t price, std::uint64_t id) {
    const bench::BookModel::Level& level = *model.level(sell, price);

    for (std::size_t index {0}; index < level.size(); ++index)
        if (level[index].id == id) return index;
    return level.size();
}

// --------------------------
// Finding orders
// --------------------------

TEST(BookModel, FindInALongLevel_ReturnsThePlaceOfEveryOrder) {
    bench::BookModel model;
    std::vector<std::uint64_t> ids;

    for (std::uint64_t i {0}; i < 2'000; ++i) {
        std::uint64_t id = 1 + i * 3;
        ids.push_back(id);
        model.add(false, PRICE, 10, id);
        if (i % 100 == 0) model.add(true, PRICE + 5, 10, id + 1);
    }

    for (std::size_t i {0}; i < ids.size(); ++i) {
        bench::BookModel::Placed placed;

        ASSERT_TRUE(model.find(ids[i], placed));
        EXPECT_EQ(placed.index, i);
        EXPECT_EQ(placed.levelSize, 2'000u);
    }
}

TEST(BookModel, CancelInTheMiddle_LeavesTheOthersFindableAtTheirNewPlace) {
    bench::BookModel model;
    for (std::uint64_t id {1}; id <= 10; ++id) model.add(false, PRICE, 10, id);

    EXPECT_TRUE(model.cancel(5));

    bench::BookModel::Placed placed;
    ASSERT_TRUE(model.find(4, placed));
    EXPECT_EQ(placed.index, 3u);
    ASSERT_TRUE(model.find(6, placed));
    EXPECT_EQ(placed.index, 4u);
    ASSERT_TRUE(model.find(10, placed));
    EXPECT_EQ(placed.index, 8u);
    EXPECT_EQ(placed.levelSize, 9u);
    EXPECT_FALSE(model.find(5, placed));
}

TEST(BookModel, FindUnknownID_ReturnsFalse) {
    bench::BookModel model;
    model.add(false, PRICE, 10, 3);

    bench::BookModel::Placed placed;
    EXPECT_FALSE(model.find(4, placed));
    EXPECT_FALSE(model.cancel(4));
}

// --------------------------
// IDs that must grow
// --------------------------

TEST(BookModel, AddWithAnIDBelowTheTail_Throws) {
    bench::BookModel model;
    model.add(false, PRICE, 10, 10);

    EXPECT_THROW(model.add(false, PRICE, 10, 5), std::logic_error);
    EXPECT_THROW(model.add(false, PRICE, 10, 10), std::logic_error);
    EXPECT_EQ(model.size(), 1u);
}

TEST(BookModel, AddWithALowerIDAtAnotherLevel_IsAccepted) {
    bench::BookModel model;
    model.add(false, PRICE, 10, 10);

    EXPECT_NO_THROW(model.add(false, PRICE - 1, 10, 5));
    EXPECT_NO_THROW(model.add(true, PRICE, 10, 4));
    EXPECT_EQ(model.size(), 3u);
}

// --------------------------
// Modify and match
// --------------------------

TEST(BookModel, ModifyToAnotherPrice_JoinsTheTailAndStaysFindable) {
    bench::BookModel model;
    for (std::uint64_t id {1}; id <= 4; ++id) model.add(false, PRICE, 10, id);
    for (std::uint64_t id {5}; id <= 6; ++id) model.add(false, PRICE + 1, 10, id);

    EXPECT_TRUE(model.modify(2, PRICE + 1, 10, 7));

    bench::BookModel::Placed placed;
    ASSERT_TRUE(model.find(7, placed));
    EXPECT_EQ(placed.price, PRICE + 1);
    EXPECT_EQ(placed.index, 2u);
    ASSERT_TRUE(model.find(3, placed));
    EXPECT_EQ(placed.index, 1u);
    EXPECT_FALSE(model.find(2, placed));
}

TEST(BookModel, ModifyDown_KeepsItsIndexAndID) {
    bench::BookModel model;
    for (std::uint64_t id {1}; id <= 4; ++id) model.add(false, PRICE, 10, id);

    EXPECT_TRUE(model.modify(3, PRICE, 4, 99));

    bench::BookModel::Placed placed;
    ASSERT_TRUE(model.find(3, placed));
    EXPECT_EQ(placed.index, 2u);
    EXPECT_EQ(placed.qty, 4u);
    EXPECT_FALSE(model.find(99, placed));
}

TEST(BookModel, MatchTakingTheHeads_LeavesTheRestFindable) {
    bench::BookModel model;
    for (std::uint64_t id {1}; id <= 6; ++id) model.add(true, PRICE, 10, id);

    EXPECT_EQ(model.match(false, PRICE, 25), 25u);

    bench::BookModel::Placed placed;
    EXPECT_FALSE(model.find(2, placed));
    ASSERT_TRUE(model.find(3, placed));
    EXPECT_EQ(placed.index, 0u);
    EXPECT_EQ(placed.qty, 5u);
    ASSERT_TRUE(model.find(6, placed));
    EXPECT_EQ(placed.index, 3u);
    EXPECT_EQ(placed.levelSize, 4u);
}

// --------------------------
// Against a linear scan
// --------------------------

TEST(BookModel, RandomOps_FindAgreesWithALinearScan) {
    bench::BookModel model;
    Rng rng(5);
    std::uint64_t nextID {1};

    for (int step {0}; step < 5'000; ++step) {
        bool sell = rng.below(2) == 1;
        std::int32_t price = PRICE + static_cast<std::int32_t>(rng.below(20));
        std::uint64_t kind = rng.below(10);

        if (model.empty() || kind < 5) {
            // Keep the sides apart so that nothing would trade
            model.add(price >= PRICE + 10, price, 1 + static_cast<std::uint32_t>(rng.below(50)), nextID++);
        } else if (kind < 7) {
            model.cancel(model.randomID(rng.next()));
        } else if (kind < 9) {
            std::uint64_t id = model.randomID(rng.next());
            bench::BookModel::Placed placed;
            model.find(id, placed);

            std::int32_t target = placed.sell ? PRICE + 10 + static_cast<std::int32_t>(rng.below(10))
                                              : PRICE + static_cast<std::int32_t>(rng.below(10));
            model.modify(id, target, 1 + static_cast<std::uint32_t>(rng.below(50)), nextID++);
        } else {
            model.match(sell, sell ? PRICE : PRICE + 19, 1 + rng.below(30));
        }

        for (int check {0}; check < 3 && !model.empty(); ++check) {
            std::uint64_t id = model.randomID(rng.next());
            bench::BookModel::Placed placed;

            ASSERT_TRUE(model.find(id, placed));
            EXPECT_EQ(placed.index, linearIndex(model, placed.sell, placed.price, id)) << "step " << step;
            EXPECT_EQ(placed.levelSize, model.level(placed.sell, placed.price)->size());
        }
    }
}

} // namespace
