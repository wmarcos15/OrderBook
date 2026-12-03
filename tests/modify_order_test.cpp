#include <gtest/gtest.h>
#include "orderbook/orderbook.hpp"
#include "orderbook/types.hpp"
#include "test_utils.hpp"

using namespace orderbook;
using namespace orderbook::test;

class ModifyOrderTest : public SidedBookTest {
protected:
    OrderResult modify(OrderID id, Price price, Quantity quantity) {
        return book_.modifyOrder(id, at(price), quantity);
    }
};

INSTANTIATE_FOR_BOTH_SIDES(ModifyOrderTest);

// --------------------------
// Nothing to modify
// --------------------------
TEST_P(ModifyOrderTest, UnknownID_IsRejectedWithTheGivenID) {
    rest(side_, 98, 250);

    expectOrderRejected(modify(2, 20, 20), RejectReason::unknownOrder, 2);
    expectOrderRejected(modify(999, 20, 20), RejectReason::unknownOrder, 999);
}

// The ID is looked up before the price and the quantity are checked
TEST_P(ModifyOrderTest, UnknownIDWithIllegalPriceAndQuantity_IsRejectedAsUnknown) {
    expectOrderRejected(modify(42, 0, 100), RejectReason::unknownOrder, 42);
    expectOrderRejected(modify(42, 98, 0), RejectReason::unknownOrder, 42);
}

TEST_P(ModifyOrderTest, IDZero_IsRejectedAsUnknown) {
    rest(side_, 98, 250);

    expectOrderRejected(modify(0, 98, 100), RejectReason::unknownOrder, 0);
}

TEST_P(ModifyOrderTest, SamePriceAndQuantity_NothingChanges) {
    OrderID id = rest(side_, 98, 250);
    rest(side_, 98, 75);
    Snapshot before = snapshotOf(book_);

    auto result = modify(id, 98, 250);

    ASSERT_NE(result.state, OrderState::rejected);
    EXPECT_EQ(result.orderID, id);
    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(result.state, OrderState::newOrder);
    EXPECT_EQ(result.filledQuantity, 0u);
    EXPECT_EQ(result.restingQuantity, 250u);
    EXPECT_EQ(result.replacedOrderID, 0u);
    EXPECT_EQ(snapshotOf(book_), before);
    expectBest(side_, id);
}

// --------------------------
// Rejected
// --------------------------
TEST_P(ModifyOrderTest, QuantityOfZero_IsRejectedAndLeavesTheOrderAlone) {
    OrderID id = rest(side_, 98, 100);
    Snapshot before = snapshotOf(book_);

    expectOrderRejected(modify(id, 98, 0), RejectReason::zeroQuantity, id);
    expectOrderRejected(modify(id, 99, 0), RejectReason::zeroQuantity, id);

    ASSERT_NE(book_.getOrder(id), nullptr);
    EXPECT_EQ(book_.getOrder(id)->getRemainingQuantity(), 100u);
    EXPECT_EQ(snapshotOf(book_), before);
}

TEST_P(ModifyOrderTest, IllegalPrice_IsRejectedAndLeavesTheOrderAlone) {
    OrderID id = rest(side_, 98, 100);
    Snapshot before = snapshotOf(book_);

    for (Price price : {0, -1, 100'001})
        expectOrderRejected(modify(id, price, 100), rejectionFor(book_, at(price)), id);

    ASSERT_NE(book_.getOrder(id), nullptr);
    EXPECT_EQ(book_.getOrder(id)->getPrice(), at(98));
    EXPECT_EQ(snapshotOf(book_), before);
}

TEST_P(ModifyOrderTest, IllegalPriceAndQuantityOfZero_ReportsThePrice) {
    OrderID id = rest(side_, 98, 100);
    Snapshot before = snapshotOf(book_);

    expectOrderRejected(book_.modifyOrder(id, 0, 0), RejectReason::priceBelowMinimum, id);
    expectOrderRejected(book_.modifyOrder(id, -1, 0), RejectReason::priceBelowMinimum, id);
    expectOrderRejected(book_.modifyOrder(id, 100'001, 0), RejectReason::priceAboveMaximum, id);

    EXPECT_EQ(snapshotOf(book_), before);
}

TEST_P(ModifyOrderTest, RejectedOnAPartlyFilledOrder_ReportsNoQuantitiesAndLeavesItUntouched) {
    OrderID id = rest(side_, 98, 100);
    OrderID behind = rest(side_, 98, 30);
    add(OrderType::IOC, other_, 98, 40);
    Snapshot before = snapshotOf(book_);

    expectOrderRejected(modify(id, 98, 0), RejectReason::zeroQuantity, id);
    expectOrderRejected(book_.modifyOrder(id, 0, 50), RejectReason::priceBelowMinimum, id);
    expectOrderRejected(book_.modifyOrder(id, 0, 0), RejectReason::priceBelowMinimum, id);

    EXPECT_EQ(snapshotOf(book_), before);
    ASSERT_NE(book_.getOrder(id), nullptr);
    EXPECT_EQ(book_.getOrder(id)->getStartQuantity(), 100u);
    EXPECT_EQ(book_.getOrder(id)->getRemainingQuantity(), 60u);
    expectLevel(side_, 98, 90, 2);
    expectBest(side_, id);

    add(OrderType::IOC, other_, 98, 60);
    EXPECT_EQ(book_.getOrder(id), nullptr);
    expectBest(side_, behind);
}

TEST_P(ModifyOrderTest, Rejected_ConsumesNoID) {
    OrderID id = rest(side_, 98, 100);

    expectOrderRejected(modify(id, 98, 0), RejectReason::zeroQuantity, id);
    expectOrderRejected(modify(id, 0, 100), rejectionFor(book_, at(0)), id);

    EXPECT_EQ(rest(side_, 98, 100), id + 1);
}

// --------------------------
// Rejected on a book with a tick
// --------------------------
class ModifyOrderTickTest : public SidedBookTest {
protected:
    ModifyOrderTickTest() : SidedBookTest(BookConfig {5, 10, 200}) {}
};

INSTANTIATE_FOR_BOTH_SIDES(ModifyOrderTickTest);

TEST_P(ModifyOrderTickTest, PriceBelowMinimumAndQuantityOfZero_ReportsThePrice) {
    OrderID id = rest(side_, 100, 100);

    expectOrderRejected(book_.modifyOrder(id, 5, 0), RejectReason::priceBelowMinimum, id);
    expectOrderRejected(book_.modifyOrder(id, 0, 0), RejectReason::priceBelowMinimum, id);
}

TEST_P(ModifyOrderTickTest, PriceAboveMaximumAndQuantityOfZero_ReportsThePrice) {
    OrderID id = rest(side_, 100, 100);

    expectOrderRejected(book_.modifyOrder(id, 205, 0), RejectReason::priceAboveMaximum, id);
    expectOrderRejected(book_.modifyOrder(id, 1'000, 0), RejectReason::priceAboveMaximum, id);
}

TEST_P(ModifyOrderTickTest, PriceOffTickAndQuantityOfZero_ReportsThePrice) {
    OrderID id = rest(side_, 100, 100);

    expectOrderRejected(book_.modifyOrder(id, 103, 0), RejectReason::priceOffTick, id);
    expectOrderRejected(book_.modifyOrder(id, 11, 0), RejectReason::priceOffTick, id);
}

TEST_P(ModifyOrderTickTest, PriceOffTick_IsRejectedAndLeavesTheOrderAlone) {
    OrderID id = rest(side_, 100, 100);
    Snapshot before = snapshotOf(book_);

    expectOrderRejected(book_.modifyOrder(id, 103, 100), RejectReason::priceOffTick, id);

    EXPECT_EQ(snapshotOf(book_), before);
    EXPECT_EQ(book_.getOrder(id)->getPrice(), at(100));
}

// --------------------------
// Quantity down
// --------------------------
TEST_P(ModifyOrderTest, QuantityDown_KeepsTheID) {
    OrderID id = rest(side_, 98, 250);

    auto result = modify(id, 98, 100);

    ASSERT_NE(result.state, OrderState::rejected);
    EXPECT_EQ(result.orderID, id);
    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(result.state, OrderState::newOrder);
    EXPECT_EQ(result.filledQuantity, 0u);
    EXPECT_EQ(result.restingQuantity, 100u);
    EXPECT_EQ(result.replacedOrderID, 0u);
    EXPECT_EQ(book_.size(), 1u);
}

TEST_P(ModifyOrderTest, QuantityDown_StartAndRemainingDropTogether) {
    OrderID id = rest(side_, 98, 250);
    rest(side_, 98, 75);

    modify(id, 98, 100);

    const Order* order = book_.getOrder(id);
    ASSERT_NE(order, nullptr);
    EXPECT_EQ(order->getRemainingQuantity(), 100u);
    EXPECT_EQ(order->getStartQuantity(), 100u);
    EXPECT_EQ(order->getOwnerID(), ownerOf(side_));
    EXPECT_EQ(order->getPrice(), at(98));
    expectLevel(side_, 98, 175, 2);
}

TEST_P(ModifyOrderTest, QuantityDown_KeepsTimePriority) {
    OrderID id = rest(side_, 98, 250);
    rest(side_, 98, 75);

    modify(id, 98, 100);

    expectBest(side_, id);
}

// Compared with what is left of the order, not with what it started with
TEST_P(ModifyOrderTest, PartiallyFilledQuantityBelowTheRemaining_KeepsTheID) {
    OrderID id = rest(side_, 98, 100);
    add(OrderType::IOC, other_, 98, 40);

    auto result = modify(id, 98, 50);

    ASSERT_NE(result.state, OrderState::rejected);
    EXPECT_EQ(result.orderID, id);
    expectLevel(side_, 98, 50, 1);
}

TEST_P(ModifyOrderTest, PartiallyFilledQuantityEqualToTheRemaining_NothingChanges) {
    OrderID id = rest(side_, 98, 100);
    rest(side_, 98, 10);
    add(OrderType::IOC, other_, 98, 40);

    auto result = modify(id, 98, 60);

    ASSERT_NE(result.state, OrderState::rejected);
    EXPECT_EQ(result.orderID, id);
    expectBest(side_, id);
    expectLevel(side_, 98, 70, 2);
}

TEST_P(ModifyOrderTest, PartiallyFilledQuantityBetweenRemainingAndStart_GetsANewID) {
    OrderID id = rest(side_, 98, 100);
    OrderID behind = rest(side_, 98, 10);
    add(OrderType::IOC, other_, 98, 40);

    auto result = modify(id, 98, 80);

    ASSERT_NE(result.state, OrderState::rejected);
    EXPECT_NE(result.orderID, id);
    expectBest(side_, behind);
    expectLevel(side_, 98, 90, 2);
}

TEST_P(ModifyOrderTest, PartiallyFilledThenShrunk_StartMinusRemainingIsWhatTraded) {
    OrderID id = rest(side_, 98, 250);
    add(OrderType::IOC, other_, 98, 50);

    modify(id, 98, 100);

    const Order* order = book_.getOrder(id);
    ASSERT_NE(order, nullptr);
    EXPECT_EQ(order->getRemainingQuantity(), 100u);
    EXPECT_EQ(order->getStartQuantity(), 150u);
    EXPECT_EQ(order->getStartQuantity() - order->getRemainingQuantity(), 50u);
    expectLevel(side_, 98, 100, 1);
}

TEST_P(ModifyOrderTest, PartiallyFilledThenShrunkTwice_StartMinusRemainingStaysWhatTraded) {
    OrderID id = rest(side_, 98, 250);
    add(OrderType::IOC, other_, 98, 50);

    modify(id, 98, 150);
    modify(id, 98, 100);

    const Order* order = book_.getOrder(id);
    ASSERT_NE(order, nullptr);
    EXPECT_EQ(order->getRemainingQuantity(), 100u);
    EXPECT_EQ(order->getStartQuantity(), 150u);
    expectLevel(side_, 98, 100, 1);
}

TEST_P(ModifyOrderTest, PartiallyFilledThenShrunkToOne_StartMinusRemainingStaysWhatTraded) {
    OrderID id = rest(side_, 98, 250);
    add(OrderType::IOC, other_, 98, 50);

    modify(id, 98, 1);

    const Order* order = book_.getOrder(id);
    ASSERT_NE(order, nullptr);
    EXPECT_EQ(order->getRemainingQuantity(), 1u);
    EXPECT_EQ(order->getStartQuantity(), 51u);
    expectLevel(side_, 98, 1, 1);
}

TEST_P(ModifyOrderTest, Shrunk_KeepsItsPlaceInTheQueueAndTheLevelCount) {
    OrderID id = rest(side_, 98, 250);
    OrderID behind = rest(side_, 98, 75);

    modify(id, 98, 100);

    expectLevel(side_, 98, 175, 2);
    add(OrderType::IOC, other_, 98, 100);
    EXPECT_EQ(book_.getOrder(id), nullptr);
    expectBest(side_, behind);
    expectLevel(side_, 98, 75, 1);
}

// --------------------------
// Quantity up
// --------------------------
TEST_P(ModifyOrderTest, QuantityUp_GetsANewID) {
    OrderID id = rest(side_, 99, 100);

    auto result = modify(id, 99, 150);

    ASSERT_NE(result.state, OrderState::rejected);
    EXPECT_NE(result.orderID, id);
    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(book_.getOrder(id), nullptr);
    ASSERT_NE(book_.getOrder(result.orderID), nullptr);
    EXPECT_EQ(book_.getOrder(result.orderID)->getOwnerID(), ownerOf(side_));
    expectLevel(side_, 99, 150, 1);
}

TEST_P(ModifyOrderTest, QuantityUp_LosesTimePriority) {
    OrderID id = rest(side_, 99, 100);
    OrderID behind = rest(side_, 99, 100);

    modify(id, 99, 150);

    expectBest(side_, behind);
}

// --------------------------
// Price change
// --------------------------
TEST_P(ModifyOrderTest, PriceChange_OrderMovesWithANewID) {
    OrderID id = rest(side_, 98, 100);
    rest(side_, 98, 30);

    auto result = modify(id, 99, 100);

    ASSERT_NE(result.state, OrderState::rejected);
    EXPECT_NE(result.orderID, id);
    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(book_.getOrder(id), nullptr);
    expectBest(side_, result.orderID);
    EXPECT_EQ(levelsOf(book_, side_), at(Levels {{99, 100, 1}, {98, 30, 1}}));

    const Order* order = book_.getOrder(result.orderID);
    ASSERT_NE(order, nullptr);
    EXPECT_EQ(order->getOwnerID(), ownerOf(side_));
    EXPECT_EQ(order->getType(), OrderType::GTC);
    EXPECT_EQ(order->getSide(), side_);
    EXPECT_EQ(order->getPrice(), at(99));
}

TEST_P(ModifyOrderTest, PriceChangeWithLessQuantity_OrderMovesWithANewID) {
    OrderID id = rest(side_, 98, 100);

    auto result = modify(id, 97, 40);

    ASSERT_NE(result.state, OrderState::rejected);
    EXPECT_NE(result.orderID, id);
    EXPECT_EQ(levelsOf(book_, side_), at(Levels {{97, 40, 1}}));
}

TEST_P(ModifyOrderTest, PriceChangeToAnOccupiedLevel_GoesBehindItsOrders) {
    OrderID id = rest(side_, 98, 100);
    OrderID ahead = rest(side_, 99, 100);

    modify(id, 99, 100);

    expectBest(side_, ahead);
    expectLevel(side_, 99, 200, 2);
}

TEST_P(ModifyOrderTest, PriceChangeAwayAndBack_LosesTimePriority) {
    OrderID id = rest(side_, 99, 100);
    OrderID behind = rest(side_, 99, 100);

    auto moved = modify(id, 98, 100);
    ASSERT_NE(moved.state, OrderState::rejected);
    modify(moved.orderID, 99, 100);

    expectBest(side_, behind);
}

TEST_P(ModifyOrderTest, BestMovedToAWorsePrice_NextOneBecomesBest) {
    OrderID id = rest(side_, 99, 100);
    OrderID nextID = rest(side_, 95, 100);

    modify(id, 90, 100);

    expectBest(side_, nextID);
    EXPECT_EQ(levelsOf(book_, side_), at(Levels {{95, 100, 1}, {90, 100, 1}}));
}

// --------------------------
// Crossing the spread
// --------------------------
TEST_P(ModifyOrderTest, PriceChangeCrossesTheSpread_TradesAndTheRemainderRests) {
    OrderID resting = rest(other_, 100, 50);
    OrderID id = rest(side_, 98, 100);

    auto result = modify(id, 100, 100);

    ASSERT_NE(result.state, OrderState::rejected);
    ASSERT_EQ(result.trades.size(), 1u);
    expectTrade(result.trades[0], result.orderID, resting, 100, 50);
    expectBest(side_, result.orderID);
    expectLevel(side_, 100, 50, 1);
    expectLevel(side_, 98, 0, 0);
    EXPECT_EQ(best(other_), nullptr);
}

TEST_P(ModifyOrderTest, PriceAndQuantityChangeCrossTheSpread_FullyFilled) {
    OrderID resting = rest(other_, 101, 200);
    OrderID id = rest(side_, 99, 50);

    auto result = modify(id, 101, 200);

    ASSERT_NE(result.state, OrderState::rejected);
    ASSERT_EQ(result.trades.size(), 1u);
    expectTrade(result.trades[0], result.orderID, resting, 101, 200);
    EXPECT_EQ(book_.getOrder(result.orderID), nullptr);
    expectEmptyBook(book_);
}

TEST_P(ModifyOrderTest, ModifiedOrderFilledLater_TradeCarriesItsOwner) {
    OrderID id = rest(other_, 105, 50);
    auto moved = modify(id, 100, 50);
    ASSERT_NE(moved.state, OrderState::rejected);

    OrderResult result = add(OrderType::GTC, side_, 100, 50);

    ASSERT_EQ(result.trades.size(), 1u);
    expectTrade(result.trades[0], result.orderID, moved.orderID, 100, 50);
}

// --------------------------
// Quantities above 2^32
// --------------------------
TEST_P(ModifyOrderTest, QuantityDownFrom6BillionTo5Billion_KeepsTheIDAndTheTotalDropsExactly) {
    OrderID id = rest(side_, 98, 6'000'000'000);
    rest(side_, 98, 3'000'000'000);

    auto result = modify(id, 98, 5'000'000'000);

    ASSERT_NE(result.state, OrderState::rejected);
    EXPECT_EQ(result.orderID, id);
    EXPECT_EQ(book_.getOrder(id)->getRemainingQuantity(), 5'000'000'000u);
    EXPECT_EQ(book_.getOrder(id)->getStartQuantity(), 5'000'000'000u);
    expectLevel(side_, 98, 8'000'000'000, 2);
}

TEST_P(ModifyOrderTest, QuantityUpFrom6BillionTo7Billion_GetsANewIDAndTheTotalIsExact) {
    OrderID id = rest(side_, 98, 6'000'000'000);
    OrderID behind = rest(side_, 98, 3'000'000'000);

    auto result = modify(id, 98, 7'000'000'000);

    ASSERT_NE(result.state, OrderState::rejected);
    EXPECT_NE(result.orderID, id);
    EXPECT_EQ(book_.getOrder(id), nullptr);
    EXPECT_EQ(book_.getOrder(result.orderID)->getStartQuantity(), 7'000'000'000u);
    expectBest(side_, behind);
    expectLevel(side_, 98, 10'000'000'000, 2);
}

TEST_P(ModifyOrderTest, PriceChangeOfAn8BillionOrder_BothLevelsAreExact) {
    OrderID id = rest(side_, 98, 8'000'000'000);
    rest(side_, 98, 3'000'000'000);
    rest(side_, 99, 4'000'000'000);

    auto result = modify(id, 99, 8'000'000'000);

    ASSERT_NE(result.state, OrderState::rejected);
    EXPECT_EQ(levelsOf(book_, side_), at(Levels {{99, 12'000'000'000, 2}, {98, 3'000'000'000, 1}}));
}
