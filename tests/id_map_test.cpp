#include <gtest/gtest.h>
#include <cstddef>
#include <random>
#include <unordered_map>
#include <utility>
#include <vector>
#include "orderbook/detail/id_map.hpp"
#include "queue_test_utils.hpp"

using namespace orderbook;
using namespace orderbook::detail;
using namespace orderbook::test;

using Ids = std::vector<OrderID>;
using Nodes = std::vector<OrderNode>;

constexpr std::size_t TINY = 8; // capacity after fit(4): four entries at most

static Nodes makeNodes(const Ids& ids) {
    Nodes nodes;
    nodes.reserve(ids.size());
    for (OrderID id : ids) nodes.push_back(makeNode(id));
    return nodes;
}

// Same formula as the map, so that the tests can pick IDs that land on the same slot
static std::size_t homeOf(OrderID id, std::size_t capacity) {
    std::size_t bits = 0;
    while ((std::size_t {1} << bits) < capacity) ++bits;
    return (id * 0x9E3779B97F4A7C15) >> (64 - bits);
}

static Ids idsWithHome(std::size_t home, std::size_t capacity, std::size_t count) {
    Ids ids;
    for (OrderID id = 1; ids.size() < count; ++id)
        if (homeOf(id, capacity) == home) ids.push_back(id);
    return ids;
}

// --------------------------
// Find, insert and erase
// --------------------------
TEST(IDMapTest, Find_EmptyMap_ReturnsNull) {
    IDMap map;

    EXPECT_EQ(map.find(1), nullptr);
    EXPECT_EQ(map.size(), 0u);
    EXPECT_EQ(map.capacity(), 0u);
}

TEST(IDMapTest, Find_AfterFitButNothingInserted_ReturnsNull) {
    IDMap map;
    map.fit(4);

    EXPECT_EQ(map.find(1), nullptr);
}

TEST(IDMapTest, Insert_ThenFind_ReturnsTheNode) {
    Nodes nodes = makeNodes({7});
    IDMap map;
    map.fit(1);

    map.insert(7, &nodes[0]);

    EXPECT_EQ(map.find(7), &nodes[0]);
    EXPECT_EQ(map.size(), 1u);
}

TEST(IDMapTest, Find_IdNotInserted_ReturnsNull) {
    Nodes nodes = makeNodes({7});
    IDMap map;
    map.fit(4);
    map.insert(7, &nodes[0]);

    EXPECT_EQ(map.find(8), nullptr);
}

TEST(IDMapTest, Erase_RemovesOnlyThatId) {
    Nodes nodes = makeNodes({1, 2, 3});
    IDMap map;
    map.fit(3);
    for (OrderNode& node : nodes) map.insert(node.order.getID(), &node);

    map.erase(2);

    EXPECT_EQ(map.find(2), nullptr);
    EXPECT_EQ(map.find(1), &nodes[0]);
    EXPECT_EQ(map.find(3), &nodes[2]);
    EXPECT_EQ(map.size(), 2u);
}

TEST(IDMapTest, Erase_ThenInsertSameId_FindsTheNewNode) {
    Nodes nodes = makeNodes({5, 5});
    IDMap map;
    map.fit(1);
    map.insert(5, &nodes[0]);

    map.erase(5);
    map.insert(5, &nodes[1]);

    EXPECT_EQ(map.find(5), &nodes[1]);
}

// --------------------------
// Collisions
// --------------------------
TEST(IDMapTest, Insert_IdsOnTheSameSlot_AllFound) {
    Ids ids = idsWithHome(3, TINY, 4);
    Nodes nodes = makeNodes(ids);
    IDMap map;
    map.fit(4);

    for (OrderNode& node : nodes) map.insert(node.order.getID(), &node);

    ASSERT_EQ(map.capacity(), TINY);
    for (std::size_t i = 0; i < ids.size(); ++i) EXPECT_EQ(map.find(ids[i]), &nodes[i]);
}

TEST(IDMapTest, Insert_RunWrapsPastTheEnd_AllFound) {
    Ids ids = idsWithHome(TINY - 1, TINY, 4);
    Nodes nodes = makeNodes(ids);
    IDMap map;
    map.fit(4);

    for (OrderNode& node : nodes) map.insert(node.order.getID(), &node);

    for (std::size_t i = 0; i < ids.size(); ++i) EXPECT_EQ(map.find(ids[i]), &nodes[i]);
}

TEST(IDMapTest, Erase_FirstOfARun_TheRestStayFindable) {
    Ids ids = idsWithHome(3, TINY, 4);
    Nodes nodes = makeNodes(ids);
    IDMap map;
    map.fit(4);
    for (OrderNode& node : nodes) map.insert(node.order.getID(), &node);

    map.erase(ids[0]);

    EXPECT_EQ(map.find(ids[0]), nullptr);
    for (std::size_t i = 1; i < ids.size(); ++i) EXPECT_EQ(map.find(ids[i]), &nodes[i]);
}

TEST(IDMapTest, Erase_MiddleOfARun_TheRestStayFindable) {
    Ids ids = idsWithHome(3, TINY, 4);
    Nodes nodes = makeNodes(ids);
    IDMap map;
    map.fit(4);
    for (OrderNode& node : nodes) map.insert(node.order.getID(), &node);

    map.erase(ids[1]);

    EXPECT_EQ(map.find(ids[1]), nullptr);
    EXPECT_EQ(map.find(ids[0]), &nodes[0]);
    EXPECT_EQ(map.find(ids[2]), &nodes[2]);
    EXPECT_EQ(map.find(ids[3]), &nodes[3]);
}

TEST(IDMapTest, Erase_MiddleOfARunThatWraps_TheRestStayFindable) {
    Ids ids = idsWithHome(TINY - 1, TINY, 4);
    Nodes nodes = makeNodes(ids);
    IDMap map;
    map.fit(4);
    for (OrderNode& node : nodes) map.insert(node.order.getID(), &node);

    map.erase(ids[1]);

    EXPECT_EQ(map.find(ids[1]), nullptr);
    EXPECT_EQ(map.find(ids[0]), &nodes[0]);
    EXPECT_EQ(map.find(ids[2]), &nodes[2]);
    EXPECT_EQ(map.find(ids[3]), &nodes[3]);
}

TEST(IDMapTest, Erase_EntryAtItsOwnSlotAfterAHole_StaysPut) {
    Ids early = idsWithHome(3, TINY, 2);
    Ids own = idsWithHome(5, TINY, 1);
    Nodes nodes = makeNodes({early[0], early[1], own[0]});
    IDMap map;
    map.fit(4);
    map.insert(early[0], &nodes[0]);
    map.insert(early[1], &nodes[1]);
    map.insert(own[0], &nodes[2]);

    map.erase(early[0]);

    EXPECT_EQ(map.find(early[1]), &nodes[1]);
    EXPECT_EQ(map.find(own[0]), &nodes[2]);
}

// --------------------------
// Capacity
// --------------------------
TEST(IDMapTest, Fit_Grows_KeepsEveryEntry) {
    Ids ids;
    for (OrderID id = 1; id <= 100; ++id) ids.push_back(id);
    Nodes nodes = makeNodes(ids);
    IDMap map;
    map.fit(100);
    for (std::size_t i = 0; i < 50; ++i) map.insert(ids[i], &nodes[i]);

    map.fit(1'000);

    EXPECT_EQ(map.capacity(), 2'048u);
    EXPECT_EQ(map.size(), 50u);
    for (std::size_t i = 0; i < 50; ++i) EXPECT_EQ(map.find(ids[i]), &nodes[i]);
}

TEST(IDMapTest, Fit_FromEmpty_ReservesTwiceTheEntriesRoundedUp) {
    IDMap map;

    map.fit(5);

    EXPECT_EQ(map.capacity(), 16u);
}

TEST(IDMapTest, Fit_EnoughRoomAlready_KeepsTheCapacity) {
    IDMap map;
    map.fit(4);

    map.fit(3);
    map.fit(4);

    EXPECT_EQ(map.capacity(), TINY);
}

TEST(IDMapTest, Fit_ModestlyOversized_KeepsTheCapacity) {
    IDMap map;
    map.fit(100);

    map.fit(40);

    EXPECT_EQ(map.capacity(), 256u);
}

TEST(IDMapTest, Fit_FarTooBig_ShrinksAndKeepsEveryEntry) {
    Ids ids;
    for (OrderID id = 1; id <= 10; ++id) ids.push_back(id);
    Nodes nodes = makeNodes(ids);
    IDMap map;
    map.fit(1'000);
    for (std::size_t i = 0; i < ids.size(); ++i) map.insert(ids[i], &nodes[i]);

    map.fit(10);

    EXPECT_EQ(map.capacity(), 32u);
    EXPECT_EQ(map.size(), 10u);
    for (std::size_t i = 0; i < ids.size(); ++i) EXPECT_EQ(map.find(ids[i]), &nodes[i]);
}

TEST(IDMapTest, Fit_SmallTableEvenIfOversized_KeepsTheCapacity) {
    IDMap map;
    map.fit(32);

    map.fit(1);

    EXPECT_EQ(map.capacity(), 64u);
}

TEST(IDMapTest, Fit_FewerThanItHolds_KeepsEveryEntry) {
    Ids ids;
    for (OrderID id = 1; id <= 10; ++id) ids.push_back(id);
    Nodes nodes = makeNodes(ids);
    IDMap map;
    map.fit(1'000);
    for (std::size_t i = 0; i < ids.size(); ++i) map.insert(ids[i], &nodes[i]);

    map.fit(0);

    for (std::size_t i = 0; i < ids.size(); ++i) EXPECT_EQ(map.find(ids[i]), &nodes[i]);
}

TEST(IDMapTest, Insert_UpToTheLoadLimit_KeepsTheCapacity) {
    Ids ids;
    for (OrderID id = 1; id <= 16; ++id) ids.push_back(id);
    Nodes nodes = makeNodes(ids);
    IDMap map;
    map.fit(16);

    for (std::size_t i = 0; i < ids.size(); ++i) map.insert(ids[i], &nodes[i]);

    EXPECT_EQ(map.capacity(), 32u);
    EXPECT_EQ(map.size(), 16u);
    for (std::size_t i = 0; i < ids.size(); ++i) EXPECT_EQ(map.find(ids[i]), &nodes[i]);
}

// --------------------------
// Moves
// --------------------------
TEST(IDMapTest, MoveConstruct_TakesTheEntriesAndEmptiesTheSource) {
    Nodes nodes = makeNodes({1, 2});
    IDMap source;
    source.fit(2);
    source.insert(1, &nodes[0]);
    source.insert(2, &nodes[1]);

    IDMap target(std::move(source));

    EXPECT_EQ(target.find(1), &nodes[0]);
    EXPECT_EQ(target.find(2), &nodes[1]);
    EXPECT_EQ(target.size(), 2u);
    EXPECT_EQ(source.find(1), nullptr);
    EXPECT_EQ(source.size(), 0u);
    EXPECT_EQ(source.capacity(), 0u);
}

TEST(IDMapTest, MoveAssign_ReplacesTheTargetAndEmptiesTheSource) {
    Nodes nodes = makeNodes({1, 2});
    IDMap source;
    source.fit(1);
    source.insert(1, &nodes[0]);
    IDMap target;
    target.fit(1);
    target.insert(2, &nodes[1]);

    target = std::move(source);

    EXPECT_EQ(target.find(1), &nodes[0]);
    EXPECT_EQ(target.find(2), nullptr);
    EXPECT_EQ(source.size(), 0u);
    EXPECT_EQ(source.find(1), nullptr);
}

TEST(IDMapTest, MovedFrom_WorksAgain) {
    Nodes nodes = makeNodes({3});
    IDMap source;
    source.fit(1);
    IDMap target(std::move(source));

    source.fit(1);
    source.insert(3, &nodes[0]);

    EXPECT_EQ(source.find(3), &nodes[0]);
    EXPECT_EQ(source.size(), 1u);
}

TEST(IDMapTest, MoveAssign_ToItself_KeepsTheEntries) {
    Nodes nodes = makeNodes({1});
    IDMap map;
    map.fit(1);
    map.insert(1, &nodes[0]);
    IDMap& same = map;

    map = std::move(same);

    EXPECT_EQ(map.find(1), &nodes[0]);
    EXPECT_EQ(map.size(), 1u);
}

// --------------------------
// Random operations
// --------------------------
TEST(IDMapTest, RandomOperations_MatchAnUnorderedMap) {
    constexpr OrderID ID_RANGE = 3'000;
    constexpr int OPERATIONS = 100'000;
    constexpr int CHECK_EVERY = 1'000;

    Ids ids;
    for (OrderID id = 1; id <= ID_RANGE; ++id) ids.push_back(id);
    Nodes nodes = makeNodes(ids);
    std::mt19937 rng(2024);
    IDMap map;
    std::unordered_map<OrderID, OrderNode*> reference;

    for (int step = 1; step <= OPERATIONS; ++step) {
        OrderID id = rng() % ID_RANGE + 1;
        OrderNode* node = &nodes[id - 1];

        if (reference.count(id) != 0) {
            map.erase(id);
            reference.erase(id);
        } else {
            if (2 * (map.size() + 1) > map.capacity()) map.fit(map.size() + 1 + rng() % 200);
            map.insert(id, node);
            reference[id] = node;
        }

        ASSERT_EQ(map.size(), reference.size());
        ASSERT_EQ(map.find(id), reference.count(id) != 0 ? node : nullptr);
        if (step % CHECK_EVERY != 0) continue;

        for (OrderID check = 1; check <= ID_RANGE; ++check) {
            auto it = reference.find(check);
            ASSERT_EQ(map.find(check), it == reference.end() ? nullptr : it->second);
        }
    }
}
