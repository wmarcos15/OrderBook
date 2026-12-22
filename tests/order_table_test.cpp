#include <gtest/gtest.h>
#include <algorithm>
#include <cstddef>
#include <limits>
#include <random>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>
#include "orderbook/detail/order_table.hpp"
#include "queue_test_utils.hpp"

using namespace orderbook;
using namespace orderbook::detail;
using namespace orderbook::test;

using SmallTable = OrderTable<4>;
using SparseTable = OrderTable<16, 4>;
using Ids = std::vector<OrderID>;
using Nodes = std::vector<OrderNode>;

// Fully built before any address is taken, so the nodes never move
static Nodes makeNodes(const Ids& ids) {
    Nodes nodes;
    nodes.reserve(ids.size());
    for (OrderID id : ids)
        nodes.push_back(makeNode(id));
    return nodes;
}

// --------------------------
// Empty table
// --------------------------
TEST(OrderTableTest, NewTable_Find_ReturnsNull) {
    SmallTable table;

    EXPECT_EQ(table.find(0), nullptr);
    EXPECT_EQ(table.find(1), nullptr);
    EXPECT_EQ(table.find(std::numeric_limits<OrderID>::max()), nullptr);
}

TEST(OrderTableTest, NewTable_Find_AllocatesNothing) {
    SmallTable table;

    table.find(0);
    table.find(1);
    table.find(std::numeric_limits<OrderID>::max());

    EXPECT_EQ(table.pageCount(), 0u);
}

// --------------------------
// Insert and find
// --------------------------
TEST(OrderTableTest, Insert_OneOrder_FindReturnsSamePointer) {
    SmallTable table;
    OrderNode a = makeNode(5);

    table.insert(5, &a);

    EXPECT_EQ(table.find(5), &a);
}

TEST(OrderTableTest, Insert_OneOrder_OtherIdsOfThePageAreNull) {
    SmallTable table;
    OrderNode a = makeNode(5);

    table.insert(5, &a);

    EXPECT_EQ(table.find(4), nullptr);
    EXPECT_EQ(table.find(6), nullptr);
    EXPECT_EQ(table.find(7), nullptr);
}

TEST(OrderTableTest, Insert_FourOrdersOfOnePage_EachIdFindsItsOwnNode) {
    SmallTable table;
    Nodes nodes = makeNodes({4, 5, 6, 7});

    for (OrderNode& node : nodes)
        table.insert(node.order.getID(), &node);

    for (OrderNode& node : nodes)
        EXPECT_EQ(table.find(node.order.getID()), &node);
    EXPECT_EQ(table.pageCount(), 1u);
}

TEST(OrderTableTest, Insert_IdsAtAPageEdge_BothFoundInTwoPages) {
    SmallTable table;
    OrderNode a = makeNode(3);
    OrderNode b = makeNode(4);

    table.insert(3, &a);
    table.insert(4, &b);

    EXPECT_EQ(table.find(3), &a);
    EXPECT_EQ(table.find(4), &b);
    EXPECT_EQ(table.pageCount(), 2u);
}

TEST(OrderTableTest, Find_IdsPastTheDirectory_ReturnNullAndAllocateNothing) {
    SmallTable table;
    OrderNode a = makeNode(1);
    table.insert(1, &a);

    EXPECT_EQ(table.find(4), nullptr);
    EXPECT_EQ(table.find(100), nullptr);
    EXPECT_EQ(table.find(std::numeric_limits<OrderID>::max()), nullptr);
    EXPECT_EQ(table.pageCount(), 1u);
}

TEST(OrderTableTest, Insert_WithAGap_SkippedIdsAreNull) {
    SmallTable table;
    OrderNode a = makeNode(1);
    OrderNode b = makeNode(41);

    table.insert(1, &a);
    table.insert(41, &b);

    EXPECT_EQ(table.find(1), &a);
    EXPECT_EQ(table.find(41), &b);
    for (OrderID id = 2; id <= 40; ++id)
        EXPECT_EQ(table.find(id), nullptr) << "id " << id;
    EXPECT_EQ(table.pageCount(), 2u);
}

TEST(OrderTableTest, Insert_LowerSkippedEntryAfterAHigherOne_BothFound) {
    SmallTable table;
    OrderNode a = makeNode(41);
    OrderNode b = makeNode(1);

    table.insert(41, &a);
    table.insert(1, &b);

    EXPECT_EQ(table.find(41), &a);
    EXPECT_EQ(table.find(1), &b);
}

TEST(OrderTableTest, Insert_OneOrderInEachOfAHundredPages_AllStillFound) {
    SmallTable table;
    Ids ids;
    for (OrderID i = 0; i < 100; ++i)
        ids.push_back(i * 4 + 1);
    Nodes nodes = makeNodes(ids);

    for (OrderNode& node : nodes)
        table.insert(node.order.getID(), &node);

    for (OrderNode& node : nodes)
        EXPECT_EQ(table.find(node.order.getID()), &node);
    EXPECT_EQ(table.pageCount(), 100u);
}

// --------------------------
// Erase
// --------------------------
TEST(OrderTableTest, Erase_OneOrder_IdIsNullAndNeighboursRemain) {
    SmallTable table;
    Nodes nodes = makeNodes({4, 5, 6});
    for (OrderNode& node : nodes)
        table.insert(node.order.getID(), &node);

    table.erase(5);

    EXPECT_EQ(table.find(5), nullptr);
    EXPECT_EQ(table.find(4), &nodes[0]);
    EXPECT_EQ(table.find(6), &nodes[2]);
}

TEST(OrderTableTest, Erase_OneOfTwoInAPage_KeepsThePageForTheOther) {
    SmallTable table;
    OrderNode a = makeNode(1);
    OrderNode b = makeNode(2);
    table.insert(1, &a);
    table.insert(2, &b);

    table.erase(1);

    EXPECT_EQ(table.find(2), &b);
    EXPECT_EQ(table.pageCount(), 1u);
}

TEST(OrderTableTest, Insert_AfterEraseInALivePage_BothFoundInOnePage) {
    SmallTable table;
    Nodes nodes = makeNodes({1, 2, 3});
    table.insert(1, &nodes[0]);
    table.insert(2, &nodes[1]);
    table.erase(1);

    table.insert(3, &nodes[2]);

    EXPECT_EQ(table.find(2), &nodes[1]);
    EXPECT_EQ(table.find(3), &nodes[2]);
    EXPECT_EQ(table.pageCount(), 1u);
}

// --------------------------
// Page reuse
// --------------------------
TEST(OrderTableTest, Insert_AfterAPageEmptied_ReusesThePageForAnotherEntry) {
    SmallTable table;
    OrderNode a = makeNode(1);
    OrderNode b = makeNode(5);
    table.insert(1, &a);
    table.erase(1);

    table.insert(5, &b);

    EXPECT_EQ(table.find(5), &b);
    EXPECT_EQ(table.pageCount(), 1u);
}

TEST(OrderTableTest, Insert_IntoAReusedPage_PageIsClean) {
    SmallTable table;
    Nodes nodes = makeNodes({4, 5, 6, 7, 9});
    for (int i = 0; i < 4; ++i)
        table.insert(nodes[i].order.getID(), &nodes[i]);
    for (OrderID id = 4; id <= 7; ++id)
        table.erase(id);

    table.insert(9, &nodes[4]);

    EXPECT_EQ(table.find(9), &nodes[4]);
    EXPECT_EQ(table.find(8), nullptr);
    EXPECT_EQ(table.find(10), nullptr);
    EXPECT_EQ(table.find(11), nullptr);
    for (OrderID id = 4; id <= 7; ++id)
        EXPECT_EQ(table.find(id), nullptr) << "id " << id;
    EXPECT_EQ(table.pageCount(), 1u);
}

TEST(OrderTableTest, Insert_IntoAnEntryThatLostItsPage_GetsAPageAgain) {
    SmallTable table;
    OrderNode a = makeNode(1);
    OrderNode b = makeNode(2);
    table.insert(1, &a);
    table.erase(1);

    table.insert(2, &b);

    EXPECT_EQ(table.find(2), &b);
    EXPECT_EQ(table.find(1), nullptr);
    EXPECT_EQ(table.pageCount(), 1u);
}

TEST(OrderTableTest, Find_StaleIdAfterPageRecycled_ReturnsNull) {
    SmallTable table;
    OrderNode a = makeNode(1);
    OrderNode b = makeNode(5); // same slot as 1, in the recycled page
    table.insert(1, &a);
    table.erase(1);
    table.insert(5, &b);

    EXPECT_EQ(table.find(1), nullptr);
}

TEST(OrderTableTest, Insert_AfterAPageThatDidNotEmpty_AllocatesAnotherPage) {
    SmallTable table;
    Nodes nodes = makeNodes({1, 2, 5});
    table.insert(1, &nodes[0]);
    table.insert(2, &nodes[1]);
    table.erase(1);

    table.insert(5, &nodes[2]);

    EXPECT_EQ(table.pageCount(), 2u);
    EXPECT_EQ(table.find(2), &nodes[1]);
    EXPECT_EQ(table.find(5), &nodes[2]);
}

TEST(OrderTableTest, Insert_WithSeveralSparePages_ReusesThemBeforeAllocating) {
    SmallTable table;
    Nodes filled = makeNodes({4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15});
    for (OrderNode& node : filled)
        table.insert(node.order.getID(), &node);
    for (OrderNode& node : filled)
        table.erase(node.order.getID());
    ASSERT_EQ(table.pageCount(), 3u);
    Nodes later = makeNodes({40, 44, 48, 52});

    for (int i = 0; i < 3; ++i)
        table.insert(later[i].order.getID(), &later[i]);

    for (int i = 0; i < 3; ++i)
        EXPECT_EQ(table.find(later[i].order.getID()), &later[i]);
    EXPECT_EQ(table.pageCount(), 3u);

    table.insert(52, &later[3]);

    EXPECT_EQ(table.find(52), &later[3]);
    EXPECT_EQ(table.pageCount(), 4u);
}

TEST(OrderTableTest, InsertAndErase_NewestPageEmptiesAThousandTimes_PageCountStaysOne) {
    SmallTable table;
    Ids ids;
    for (OrderID id = 1; id <= 1000; ++id)
        ids.push_back(id);
    Nodes nodes = makeNodes(ids);

    for (OrderNode& node : nodes) {
        table.insert(node.order.getID(), &node);
        table.erase(node.order.getID());
    }

    EXPECT_EQ(table.pageCount(), 1u);
}

TEST(OrderTableTest, InsertAndErase_AroundAnOldOrder_ItsPageAndOneSpareAreKept) {
    SmallTable table;
    Ids ids {1};
    for (OrderID id = 4; id <= 400; ++id)
        ids.push_back(id);
    Nodes nodes = makeNodes(ids);
    table.insert(1, &nodes[0]);

    for (std::size_t i = 1; i < nodes.size(); ++i) {
        table.insert(nodes[i].order.getID(), &nodes[i]);
        table.erase(nodes[i].order.getID());
    }

    EXPECT_EQ(table.pageCount(), 2u);
    EXPECT_EQ(table.find(1), &nodes[0]);
}

TEST(OrderTableTest, SlidingWindow_EightLiveOrders_PageCountStaysBounded) {
    constexpr OrderID WINDOW = 8;
    constexpr OrderID LAST = 1000;
    // Up to 9 consecutive IDs are live, which span at most 3 pages of 4
    constexpr std::size_t MAX_PAGES = 3;
    SmallTable table;
    Ids ids;
    for (OrderID id = 1; id <= LAST; ++id)
        ids.push_back(id);
    Nodes nodes = makeNodes(ids);
    std::size_t highest = 0;

    for (OrderID id = 1; id <= LAST; ++id) {
        table.insert(id, &nodes[id - 1]);
        if (id > WINDOW) table.erase(id - WINDOW);
        highest = std::max(highest, table.pageCount());
    }

    EXPECT_LE(highest, MAX_PAGES);
    for (OrderID id = 1; id <= LAST - WINDOW; ++id)
        EXPECT_EQ(table.find(id), nullptr) << "id " << id;
    for (OrderID id = LAST - WINDOW + 1; id <= LAST; ++id)
        EXPECT_EQ(table.find(id), &nodes[id - 1]) << "id " << id;
}

// --------------------------
// Randomised
// --------------------------
TEST(OrderTableTest, RandomInsertsAndErases_AgreeWithAReferenceMap) {
    constexpr std::size_t COUNT = 5000;
    std::mt19937 rng(12345);
    Ids ids;
    OrderID next = 1;
    for (std::size_t i = 0; i < COUNT; ++i) {
        ids.push_back(next);
        next += 1 + rng() % 3; // skipped IDs, as IOCs leave
    }
    Nodes nodes = makeNodes(ids);
    SmallTable table;
    std::unordered_map<OrderID, OrderNode*> reference;
    Ids live;

    for (std::size_t i = 0; i < COUNT; ++i) {
        table.insert(ids[i], &nodes[i]);
        reference[ids[i]] = &nodes[i];
        live.push_back(ids[i]);

        if (rng() % 2 == 0) {
            std::size_t pick = rng() % live.size();
            OrderID victim = live[pick];
            live[pick] = live.back();
            live.pop_back();
            table.erase(victim);
            reference.erase(victim);
        }
    }

    for (OrderID id = 0; id <= ids.back() + 10; ++id) {
        auto it = reference.find(id);
        OrderNode* expected = it == reference.end() ? nullptr : it->second;
        EXPECT_EQ(table.find(id), expected) << "id " << id;
    }

    for (OrderID id : live)
        table.erase(id);

    for (OrderID id = 0; id <= ids.back() + 10; ++id)
        EXPECT_EQ(table.find(id), nullptr) << "id " << id;
}

// --------------------------
// Thin pages and the overflow
// --------------------------
// Pages of 16 IDs that move at 4 orders or fewer. ID 32 opens the page after 16..31.
template<class Table>
static void insertAll(Table& table, Nodes& nodes) {
    for (OrderNode& node : nodes)
        table.insert(node.order.getID(), &node);
}

static Ids range(OrderID first, OrderID last) {
    Ids ids;
    for (OrderID id = first; id <= last; ++id)
        ids.push_back(id);
    return ids;
}

TEST(OrderTableTest, ClosedPageFallsToThreshold_OrdersMoveAndPageIsReleased) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 32));
    insertAll(table, nodes);

    for (OrderID id = 16; id <= 27; ++id)
        table.erase(id);

    EXPECT_EQ(table.overflowSize(), 4u);
    for (OrderID id = 28; id <= 31; ++id)
        EXPECT_EQ(table.find(id), &nodes[id - 16]) << "id " << id;
    EXPECT_EQ(table.find(32), &nodes[16]);
    EXPECT_EQ(table.pageCount(), 2u); // the newest page and a spare one
}

TEST(OrderTableTest, ClosedPageOfFourSlots_LastOrderMoves) {
    OrderTable<4, 1> table;
    Nodes nodes = makeNodes(range(4, 8));
    insertAll(table, nodes);

    for (OrderID id = 4; id <= 6; ++id)
        table.erase(id);

    EXPECT_EQ(table.overflowSize(), 1u);
    EXPECT_EQ(table.find(7), &nodes[3]);
    EXPECT_EQ(table.find(8), &nodes[4]);
}

TEST(OrderTableTest, ClosedPageAtThresholdPlusOne_StaysOnItsPage) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 32));
    insertAll(table, nodes);

    for (OrderID id = 16; id <= 26; ++id)
        table.erase(id);

    EXPECT_EQ(table.overflowSize(), 0u);
    EXPECT_EQ(table.pageCount(), 2u);
    for (OrderID id = 27; id <= 31; ++id)
        EXPECT_EQ(table.find(id), &nodes[id - 16]) << "id " << id;
}

TEST(OrderTableTest, NewestPageUnderThreshold_StaysOnItsPage) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 31));
    insertAll(table, nodes);

    for (OrderID id = 16; id <= 30; ++id)
        table.erase(id);

    EXPECT_EQ(table.overflowSize(), 0u);
    EXPECT_EQ(table.find(31), &nodes[15]);
    EXPECT_EQ(table.pageCount(), 1u);
}

TEST(OrderTableTest, NewestPageEmptied_PageIsReleasedToo) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 31));
    insertAll(table, nodes);

    for (OrderNode& node : nodes)
        table.erase(node.order.getID());

    EXPECT_EQ(table.overflowSize(), 0u);
    EXPECT_EQ(table.pageCount(), 1u); // as a spare
    EXPECT_EQ(table.find(31), nullptr);
}

TEST(OrderTableTest, PageThinWhenTheNextOpens_IsMovedThen) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 32));
    for (std::size_t i = 0; i < 16; ++i)
        table.insert(nodes[i].order.getID(), &nodes[i]);
    for (OrderID id = 16; id <= 28; ++id)
        table.erase(id);
    ASSERT_EQ(table.overflowSize(), 0u);

    table.insert(32, &nodes[16]);

    EXPECT_EQ(table.overflowSize(), 3u);
    for (OrderID id = 29; id <= 32; ++id)
        EXPECT_EQ(table.find(id), &nodes[id - 16]) << "id " << id;
}

TEST(OrderTableTest, PageAboveThresholdWhenTheNextOpens_StaysOnItsPage) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 32));
    for (std::size_t i = 0; i < 16; ++i)
        table.insert(nodes[i].order.getID(), &nodes[i]);
    for (OrderID id = 16; id <= 26; ++id)
        table.erase(id);

    table.insert(32, &nodes[16]);

    EXPECT_EQ(table.overflowSize(), 0u);
    EXPECT_EQ(table.pageCount(), 2u);
}

TEST(OrderTableTest, OverflowOrder_FoundAndErased) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 32));
    insertAll(table, nodes);
    for (OrderID id = 16; id <= 27; ++id)
        table.erase(id);

    table.erase(29);

    EXPECT_EQ(table.find(29), nullptr);
    EXPECT_EQ(table.find(28), &nodes[12]);
    EXPECT_EQ(table.overflowSize(), 3u);

    table.erase(28);
    table.erase(30);
    table.erase(31);

    EXPECT_EQ(table.overflowSize(), 0u);
    EXPECT_EQ(table.find(32), &nodes[16]);
}

TEST(OrderTableTest, MovedPage_ReusedClean) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 32));
    insertAll(table, nodes);
    for (OrderID id = 16; id <= 27; ++id)
        table.erase(id);
    OrderNode later = makeNode(48);

    table.insert(48, &later);

    EXPECT_EQ(table.pageCount(), 2u);
    EXPECT_EQ(table.find(48), &later);
    for (OrderID id = 49; id <= 63; ++id)
        EXPECT_EQ(table.find(id), nullptr) << "id " << id;
}

TEST(OrderTableTest, FifthSparePage_IsGivenBack) {
    SparseTable table;
    // Five orders on each of six pages, so that none is thin when the next opens
    Ids ids;
    for (OrderID page = 1; page <= 6; ++page) {
        for (OrderID id = page * 16; id < page * 16 + 5; ++id)
            ids.push_back(id);
    }
    Nodes nodes = makeNodes(ids);
    insertAll(table, nodes);

    for (OrderID id = 16; id < 96; ++id) {
        if (table.find(id) != nullptr) table.erase(id);
    }

    EXPECT_EQ(table.pageCount(), 5u); // the last page and four spares
    EXPECT_EQ(table.overflowSize(), 0u);
}

TEST(OrderTableTest, IdsAcrossAPageEdge_FoundBeforeAndAfterTheMove) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 48));
    insertAll(table, nodes);

    for (OrderID id = 33; id <= 46; ++id)
        table.erase(id);

    EXPECT_EQ(table.find(31), &nodes[15]);
    EXPECT_EQ(table.find(32), &nodes[16]);
    EXPECT_EQ(table.find(47), &nodes[31]);
    EXPECT_EQ(table.find(33), nullptr);

    for (OrderID id = 16; id <= 30; ++id)
        table.erase(id);

    EXPECT_EQ(table.find(31), &nodes[15]);
    EXPECT_EQ(table.find(32), &nodes[16]);
    EXPECT_EQ(table.find(47), &nodes[31]);
    EXPECT_EQ(table.find(30), nullptr);
    EXPECT_EQ(table.find(48), &nodes[32]);
}

TEST(OrderTableTest, LowerIdAfterAHigherOne_GoesToTheOverflow) {
    SparseTable table;
    OrderNode a = makeNode(100);
    OrderNode b = makeNode(1);

    table.insert(100, &a);
    table.insert(1, &b);

    EXPECT_EQ(table.overflowSize(), 1u);
    EXPECT_EQ(table.find(100), &a);
    EXPECT_EQ(table.find(1), &b);

    table.erase(1);

    EXPECT_EQ(table.find(1), nullptr);
    EXPECT_EQ(table.overflowSize(), 0u);
}

TEST(OrderTableTest, Find_IdsPastTheDirectoryWithAnOverflow_ReturnNull) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 32));
    insertAll(table, nodes);
    for (OrderID id = 16; id <= 27; ++id)
        table.erase(id);

    EXPECT_EQ(table.find(27), nullptr);
    EXPECT_EQ(table.find(1000), nullptr);
    EXPECT_EQ(table.find(std::numeric_limits<OrderID>::max()), nullptr);
}

TEST(OrderTableTest, Bytes_EmptyTable_IsZero) {
    SparseTable table;

    EXPECT_EQ(table.bytes(), 0u);
}

TEST(OrderTableTest, Bytes_AfterAMove_CountsTheOverflow) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 32));
    insertAll(table, nodes);
    for (OrderID id = 16; id <= 27; ++id)
        table.erase(id);

    // The load is at most one half, so the overflow has at least twice its entries in slots
    ASSERT_EQ(table.overflowSize(), 4u);
    EXPECT_GE(table.bytes(), table.pageCount() * 16 * sizeof(OrderNode*)
        + 2 * table.overflowSize() * (sizeof(OrderID) + sizeof(OrderNode*)));
}

// --------------------------
// Randomised, with thin pages
// --------------------------
TEST(OrderTableTest, RandomRunWithThinPages_AgreesWithAReferenceMap) {
    constexpr std::size_t COUNT = 20'000;
    constexpr std::size_t KEPT_ONE_IN = 50;
    constexpr std::size_t CHECK_EVERY = 500;
    std::mt19937 rng(54321);
    Ids ids;
    OrderID next = 1;
    for (std::size_t i = 0; i < COUNT; ++i) {
        ids.push_back(next);
        next += 1 + rng() % 3;
    }
    Nodes nodes = makeNodes(ids);
    SparseTable table;
    std::unordered_map<OrderID, OrderNode*> reference;
    Ids live;
    Ids kept;

    for (std::size_t i = 0; i < COUNT; ++i) {
        table.insert(ids[i], &nodes[i]);
        reference[ids[i]] = &nodes[i];
        if (i % KEPT_ONE_IN == 0) kept.push_back(ids[i]);
        else live.push_back(ids[i]);

        if (!live.empty() && rng() % 3 != 0) {
            std::size_t pick = rng() % live.size();
            OrderID victim = live[pick];
            live[pick] = live.back();
            live.pop_back();
            table.erase(victim);
            reference.erase(victim);
        }

        if (i % CHECK_EVERY != 0) continue;
        for (OrderID id = 0; id <= ids[i] + 20; ++id) {
            auto it = reference.find(id);
            OrderNode* expected = it == reference.end() ? nullptr : it->second;
            ASSERT_EQ(table.find(id), expected) << "id " << id << " after " << i << " inserts";
        }
        // A page in use holds more than 4 orders, except the newest one
        EXPECT_LE(table.pageCount(), reference.size() / 5 + 1 + 4);
    }

    for (OrderID id : live)
        table.erase(id);
    for (OrderID id : kept)
        table.erase(id);

    for (OrderID id = 0; id <= ids.back() + 20; ++id)
        EXPECT_EQ(table.find(id), nullptr) << "id " << id;
    EXPECT_EQ(table.overflowSize(), 0u);
    EXPECT_LE(table.pageCount(), 4u);
}

// --------------------------
// Directory front
// --------------------------
// Pages 1 and 2 close and the directory starts at page 2 once ID 48 opens page 3
static void slideFront(SparseTable& table, Nodes& nodes, OrderNode& far) {
    insertAll(table, nodes);
    for (OrderID id = 16; id <= 27; ++id)
        table.erase(id);
    table.insert(48, &far);
}

TEST(OrderTableTest, IdsBelowTheBase_FoundInTheOverflowOrNull) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 32));
    OrderNode far = makeNode(48);
    slideFront(table, nodes, far);

    EXPECT_EQ(table.find(30), &nodes[14]);
    EXPECT_EQ(table.find(31), &nodes[15]);
    EXPECT_EQ(table.find(27), nullptr);
    EXPECT_EQ(table.find(5), nullptr);
    EXPECT_EQ(table.find(0), nullptr);
    EXPECT_EQ(table.find(48), &far);

    table.erase(30);

    EXPECT_EQ(table.find(30), nullptr);
    EXPECT_EQ(table.find(31), &nodes[15]);
}

TEST(OrderTableTest, InsertBelowTheBase_GoesToTheOverflowAndIsFound) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 32));
    OrderNode far = makeNode(48);
    slideFront(table, nodes, far);
    OrderNode low = makeNode(3);
    std::size_t before = table.overflowSize();

    table.insert(3, &low);

    EXPECT_EQ(table.overflowSize(), before + 1);
    EXPECT_EQ(table.find(3), &low);
    EXPECT_EQ(table.find(48), &far);

    table.erase(3);

    EXPECT_EQ(table.find(3), nullptr);
}

TEST(OrderTableTest, InsertAfterTheDirectoryEmptied_FoundAndTheSparePageReused) {
    SparseTable table;
    OrderNode a = makeNode(16);
    OrderNode b = makeNode(4000);
    table.insert(16, &a);
    table.erase(16);

    table.insert(4000, &b);

    EXPECT_EQ(table.find(4000), &b);
    EXPECT_EQ(table.find(16), nullptr);
    EXPECT_EQ(table.pageCount(), 1u); // the spare page is taken again
}

TEST(OrderTableTest, LongSlidingRun_DirectoryStopsGrowing) {
    constexpr OrderID WINDOW = 8;
    constexpr OrderID LAST = 20'000;
    // Without the trim the directory alone would reach 1,250 entries of 16 bytes
    constexpr std::size_t MAX_BYTES = 4096;
    SparseTable table;
    Ids ids;
    for (OrderID id = 1; id <= LAST; ++id)
        ids.push_back(id);
    Nodes nodes = makeNodes(ids);
    std::size_t highest = 0;

    for (OrderID id = 1; id <= LAST; ++id) {
        table.insert(id, &nodes[id - 1]);
        if (id > WINDOW) table.erase(id - WINDOW);
        highest = std::max(highest, table.bytes());
    }

    EXPECT_LE(highest, MAX_BYTES);
    EXPECT_EQ(table.find(1), nullptr);
    for (OrderID id = LAST - WINDOW + 1; id <= LAST; ++id)
        EXPECT_EQ(table.find(id), &nodes[id - 1]) << "id " << id;
}

TEST(OrderTableTest, LongRunOfAscendingIds_MemoryFollowsTheLiveOrders) {
    constexpr OrderID LAST = 3'000'000;
    constexpr OrderID WINDOW = 2'000;
    constexpr OrderID KEEP_EVERY = 5'000;
    constexpr OrderID CHECK_EVERY = 100'000;
    constexpr std::size_t PAGE_BYTES = 4096 * sizeof(OrderNode*);
    // Two pages for the window, four spare, and one for the overflow's room and the directory.
    // A kept order takes at most four 16-byte slots of the overflow.
    constexpr std::size_t WINDOW_PAGES = (WINDOW + 4096 - 1) / 4096 + 1;
    constexpr std::size_t KEPT_BYTES = 64;
    constexpr std::size_t PAGES = WINDOW_PAGES + 4 + 1;

    OrderTable<> table;
    // Nodes are reused once their order is erased, so the run does not need 3 million of them
    Nodes pool(WINDOW + LAST / KEEP_EVERY + 1, makeNode(0));
    std::vector<std::size_t> freeSlots;
    for (std::size_t slot = 0; slot < pool.size(); ++slot)
        freeSlots.push_back(slot);
    std::vector<std::size_t> slotOfLive(WINDOW);
    std::size_t kept = 0;

    for (OrderID id = 1; id <= LAST; ++id) {
        if (id > WINDOW) {
            OrderID old = id - WINDOW;
            std::size_t slot = slotOfLive[old % WINDOW];
            if (old % KEEP_EVERY == 0) {
                ++kept;
            } else {
                table.erase(old);
                freeSlots.push_back(slot);
            }
        }

        std::size_t slot = freeSlots.back();
        freeSlots.pop_back();
        pool[slot] = makeNode(id);
        slotOfLive[id % WINDOW] = slot;
        table.insert(id, &pool[slot]);

        if (id % CHECK_EVERY == 0) {
            EXPECT_LE(table.bytes(), PAGES * PAGE_BYTES + KEPT_BYTES * kept) << "id " << id;
        }
    }
}

// --------------------------
// Copy and move
// --------------------------
TEST(OrderTableTest, Traits_CopyIsDeletedAndMoveIsAllowed) {
    EXPECT_FALSE(std::is_copy_constructible_v<SmallTable>);
    EXPECT_FALSE(std::is_copy_assignable_v<SmallTable>);
    EXPECT_TRUE(std::is_move_constructible_v<SmallTable>);
    EXPECT_TRUE(std::is_move_assignable_v<SmallTable>);
}

TEST(OrderTableTest, MoveConstruct_NewTableFindsTheSamePointers) {
    SmallTable table;
    OrderNode a = makeNode(1);
    OrderNode b = makeNode(9);
    table.insert(1, &a);
    table.insert(9, &b);

    SmallTable moved(std::move(table));

    EXPECT_EQ(moved.find(1), &a);
    EXPECT_EQ(moved.find(9), &b);
    EXPECT_EQ(moved.pageCount(), 2u);
}

TEST(OrderTableTest, MoveConstruct_NewTableCanEraseAndReuseASparePage) {
    SmallTable table;
    Nodes nodes = makeNodes({1, 5, 9});
    table.insert(1, &nodes[0]);
    table.insert(5, &nodes[1]);
    table.erase(5); // leaves a spare page before the move
    SmallTable moved(std::move(table));

    moved.insert(9, &nodes[2]);

    EXPECT_EQ(moved.pageCount(), 2u);
    EXPECT_EQ(moved.find(9), &nodes[2]);
    moved.erase(1);
    EXPECT_EQ(moved.find(1), nullptr);
    EXPECT_EQ(moved.find(9), &nodes[2]);
}

TEST(OrderTableTest, MovedFrom_IsEmptyAndUsableAgain) {
    SmallTable table;
    Nodes nodes = makeNodes({1, 2});
    table.insert(1, &nodes[0]);
    SmallTable moved(std::move(table));

    EXPECT_EQ(table.find(1), nullptr);
    EXPECT_EQ(table.pageCount(), 0u);

    table.insert(2, &nodes[1]);

    EXPECT_EQ(table.find(2), &nodes[1]);
    EXPECT_EQ(table.pageCount(), 1u);
    EXPECT_EQ(moved.find(1), &nodes[0]);
    EXPECT_EQ(moved.find(2), nullptr);
}

TEST(OrderTableTest, MoveAssign_OntoANonEmptyTable_OldEntriesAreGone) {
    SmallTable target;
    SmallTable source;
    Nodes nodes = makeNodes({1, 5, 9});
    target.insert(1, &nodes[0]);
    target.insert(5, &nodes[1]);
    source.insert(9, &nodes[2]);

    target = std::move(source);

    EXPECT_EQ(target.find(1), nullptr);
    EXPECT_EQ(target.find(5), nullptr);
    EXPECT_EQ(target.find(9), &nodes[2]);
    EXPECT_EQ(target.pageCount(), 1u);
}

TEST(OrderTableTest, MoveConstruct_KeepsOverflowEntries) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 32));
    insertAll(table, nodes);
    for (OrderID id = 16; id <= 27; ++id)
        table.erase(id);

    SparseTable moved(std::move(table));

    EXPECT_EQ(moved.overflowSize(), 4u);
    EXPECT_EQ(moved.find(30), &nodes[14]);
    moved.erase(30);
    EXPECT_EQ(moved.find(30), nullptr);
    EXPECT_EQ(moved.overflowSize(), 3u);
}

TEST(OrderTableTest, MovedFromWithOverflow_FindsNothingAndWorksAgain) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 32));
    insertAll(table, nodes);
    for (OrderID id = 16; id <= 27; ++id)
        table.erase(id);
    SparseTable moved(std::move(table));

    EXPECT_EQ(table.find(30), nullptr);
    EXPECT_EQ(table.overflowSize(), 0u);
    EXPECT_EQ(table.pageCount(), 0u);

    OrderNode again = makeNode(5);
    table.insert(5, &again);

    EXPECT_EQ(table.find(5), &again);
    EXPECT_EQ(table.find(30), nullptr);
}

TEST(OrderTableTest, MoveAssign_OntoATableWithAnOverflow_OldOverflowIsGone) {
    SparseTable target;
    SparseTable source;
    Nodes targetNodes = makeNodes(range(16, 32));
    insertAll(target, targetNodes);
    for (OrderID id = 16; id <= 27; ++id)
        target.erase(id);
    OrderNode other = makeNode(7);
    source.insert(7, &other);

    target = std::move(source);

    EXPECT_EQ(target.overflowSize(), 0u);
    EXPECT_EQ(target.find(30), nullptr);
    EXPECT_EQ(target.find(7), &other);
}

TEST(OrderTableTest, SelfMoveAssign_LeavesTheTableUnchanged) {
    SparseTable table;
    OrderNode a = makeNode(7);
    table.insert(7, &a);
    SparseTable& same = table;

    table = std::move(same);

    EXPECT_EQ(table.find(7), &a);
}

TEST(OrderTableTest, MoveConstruct_KeepsTheBaseOfATrimmedDirectory) {
    SparseTable table;
    Nodes nodes = makeNodes(range(16, 32));
    OrderNode far = makeNode(48);
    slideFront(table, nodes, far);

    SparseTable moved(std::move(table));

    EXPECT_EQ(moved.find(30), &nodes[14]);
    EXPECT_EQ(moved.find(48), &far);
    EXPECT_EQ(moved.find(5), nullptr);
    EXPECT_EQ(table.find(48), nullptr);

    OrderNode next = makeNode(64);
    moved.insert(64, &next);

    EXPECT_EQ(moved.find(64), &next);
    EXPECT_EQ(moved.find(48), &far);
}

TEST(OrderTableTest, MoveAssign_OntoATrimmedDirectory_TakesTheOtherBase) {
    SparseTable target;
    Nodes nodes = makeNodes(range(16, 32));
    OrderNode far = makeNode(48);
    slideFront(target, nodes, far);
    SparseTable source;
    OrderNode low = makeNode(3);
    source.insert(3, &low);

    target = std::move(source);

    EXPECT_EQ(target.find(3), &low);
    EXPECT_EQ(target.find(30), nullptr);
    EXPECT_EQ(target.find(48), nullptr);
}

// --------------------------
// Default page size
// --------------------------
TEST(OrderTableTest, DefaultPageSize_IdsAroundTheBoundaryLandInDifferentPages) {
    OrderTable<> table;
    OrderNode a = makeNode(4095);
    OrderNode b = makeNode(4096);

    table.insert(4095, &a);
    table.insert(4096, &b);

    EXPECT_EQ(table.find(4095), &a);
    EXPECT_EQ(table.find(4096), &b);
    EXPECT_EQ(table.pageCount(), 2u);
}
