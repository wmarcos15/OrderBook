#include <gtest/gtest.h>
#include "orderbook/orderbook.hpp"
#include "orderbook/types.hpp"
#include "test_utils.hpp"

using namespace orderbook;
using namespace orderbook::test;

// OWNER sits on both sides of the book, so that its orders can trade with each other
constexpr OwnerID OWNER = 10;

// The incoming orders are on side_ and the resting ones on the other side
class OrderResultTest : public SidedBookTest {
protected:
    OrderID restOwn(Side side, Price price, Quantity quantity) {
        return book_.addOrder(OWNER, OrderType::GTC, side, at(price), quantity).orderID;
    }

    OrderResult sendOwn(OrderType type, Price price, Quantity quantity) {
        return book_.addOrder(OWNER, type, side_, at(price), quantity);
    }

    OrderResult sendMarket(Quantity quantity) {
        return book_.addMarketOrder(ownerOf(side_), side_, quantity);
    }

    OrderResult modify(OrderID id, Price price, Quantity quantity) {
        return book_.modifyOrder(id, at(price), quantity);
    }

    OrderResult cancel(OrderID id, CancelReason reason = CancelReason::requested) {
        return book_.cancelOrder(id, reason);
    }

    void useCancelOldest() {
        book_.setSelfTradePolicy(OWNER, SelfTradePolicy::cancelOldest);
    }

    static void expectResult(const OrderResult& result, OrderState state, CancelReason reason,
                             Quantity filled, Quantity resting) {
        EXPECT_EQ(result.state, state);
        EXPECT_EQ(result.cancelReason, reason);
        EXPECT_EQ(result.filledQuantity, filled);
        EXPECT_EQ(result.restingQuantity, resting);
    }
};

INSTANTIATE_FOR_BOTH_SIDES(OrderResultTest);

// --------------------------
// GTC
// --------------------------
TEST_P(OrderResultTest, GTCNothingToTrade_NewOrder) {
    OrderResult result = add(OrderType::GTC, side_, 100, 50);

    expectResult(result, OrderState::newOrder, CancelReason::none, 0, 50);
    EXPECT_EQ(result.replacedOrderID, 0u);
    EXPECT_TRUE(result.trades.empty());
    EXPECT_TRUE(result.selfTradeCancelledIDs.empty());
}

TEST_P(OrderResultTest, GTCNotCrossing_NewOrder) {
    rest(other_, 101, 20);

    OrderResult result = add(OrderType::GTC, side_, 100, 50);

    expectResult(result, OrderState::newOrder, CancelReason::none, 0, 50);
}

TEST_P(OrderResultTest, GTCTradesPartAndRests_PartiallyFilled) {
    rest(other_, 100, 20);

    OrderResult result = add(OrderType::GTC, side_, 100, 50);

    expectResult(result, OrderState::partiallyFilled, CancelReason::none, 20, 30);
    EXPECT_EQ(tradeQuantities(result.trades), (Quantities {20}));
}

TEST_P(OrderResultTest, GTCTradesOneUnitAndRests_PartiallyFilled) {
    rest(other_, 100, 1);

    OrderResult result = add(OrderType::GTC, side_, 100, 50);

    expectResult(result, OrderState::partiallyFilled, CancelReason::none, 1, 49);
}

TEST_P(OrderResultTest, GTCTradesAll_Filled) {
    rest(other_, 100, 20);
    rest(other_, 100, 40);

    OrderResult result = add(OrderType::GTC, side_, 100, 50);

    expectResult(result, OrderState::filled, CancelReason::none, 50, 0);
    EXPECT_EQ(tradeQuantities(result.trades), (Quantities {20, 30}));
}

// --------------------------
// IOC
// --------------------------
TEST_P(OrderResultTest, IOCTradesPart_CancelledUnfilled) {
    rest(other_, 100, 20);

    OrderResult result = add(OrderType::IOC, side_, 100, 50);

    expectResult(result, OrderState::cancelled, CancelReason::unfilled, 20, 0);
}

TEST_P(OrderResultTest, IOCTradesAll_Filled) {
    rest(other_, 100, 50);

    OrderResult result = add(OrderType::IOC, side_, 100, 50);

    expectResult(result, OrderState::filled, CancelReason::none, 50, 0);
}

TEST_P(OrderResultTest, IOCNothingToTrade_CancelledUnfilled) {
    OrderResult result = add(OrderType::IOC, side_, 100, 50);

    expectResult(result, OrderState::cancelled, CancelReason::unfilled, 0, 0);
}

TEST_P(OrderResultTest, IOCNotCrossing_CancelledUnfilled) {
    rest(other_, 101, 20);

    OrderResult result = add(OrderType::IOC, side_, 100, 50);

    expectResult(result, OrderState::cancelled, CancelReason::unfilled, 0, 0);
}

// --------------------------
// Market
// --------------------------
TEST_P(OrderResultTest, MarketTradesPart_CancelledUnfilled) {
    rest(other_, 100, 20);

    OrderResult result = sendMarket(50);

    expectResult(result, OrderState::cancelled, CancelReason::unfilled, 20, 0);
}

TEST_P(OrderResultTest, MarketTradesAll_Filled) {
    rest(other_, 100, 20);
    rest(other_, 200, 40);

    OrderResult result = sendMarket(50);

    expectResult(result, OrderState::filled, CancelReason::none, 50, 0);
}

TEST_P(OrderResultTest, MarketNothingToTrade_CancelledUnfilled) {
    OrderResult result = sendMarket(50);

    expectResult(result, OrderState::cancelled, CancelReason::unfilled, 0, 0);
}

// --------------------------
// FOK
// --------------------------
TEST_P(OrderResultTest, FOKFills_Filled) {
    rest(other_, 100, 20);
    rest(other_, 100, 40);

    OrderResult result = add(OrderType::FOK, side_, 100, 50);

    expectResult(result, OrderState::filled, CancelReason::none, 50, 0);
}

TEST_P(OrderResultTest, FOKWithoutEnoughLiquidity_CancelledFillOrKill) {
    rest(other_, 100, 20);

    OrderResult result = add(OrderType::FOK, side_, 100, 50);

    expectResult(result, OrderState::cancelled, CancelReason::fillOrKill, 0, 0);
    EXPECT_TRUE(result.trades.empty());
}

TEST_P(OrderResultTest, FOKStoppedByItsOwnOrder_CancelledSelfTrade) {
    restOwn(other_, 100, 50);

    OrderResult result = sendOwn(OrderType::FOK, 100, 10);

    expectResult(result, OrderState::cancelled, CancelReason::selfTrade, 0, 0);
    EXPECT_TRUE(result.trades.empty());
}

TEST_P(OrderResultTest, CancelOldestFOKThatFills_FilledWithTheOwnIDs) {
    useCancelOldest();
    rest(other_, 100, 20);
    OrderID own = restOwn(other_, 100, 30);
    rest(other_, 100, 20);

    OrderResult result = sendOwn(OrderType::FOK, 100, 40);

    expectResult(result, OrderState::filled, CancelReason::none, 40, 0);
    EXPECT_EQ(result.selfTradeCancelledIDs, (IDs {own}));
}

// --------------------------
// Self trade
// --------------------------
TEST_P(OrderResultTest, CancelNewestAfterAPartialFill_CancelledSelfTrade) {
    rest(other_, 100, 30);
    restOwn(other_, 100, 30);

    OrderResult result = sendOwn(OrderType::GTC, 100, 50);

    expectResult(result, OrderState::cancelled, CancelReason::selfTrade, 30, 0);
    EXPECT_TRUE(result.selfTradeCancelledIDs.empty());
}

TEST_P(OrderResultTest, CancelOldestGTCThatRests_NewOrderWithTheOwnIDs) {
    useCancelOldest();
    IDs own {restOwn(other_, 100, 20), restOwn(other_, 100, 10)};

    OrderResult result = sendOwn(OrderType::GTC, 100, 50);

    expectResult(result, OrderState::newOrder, CancelReason::none, 0, 50);
    EXPECT_EQ(result.selfTradeCancelledIDs, own);
}

TEST_P(OrderResultTest, CancelOldestGTCAfterAPartialFill_PartiallyFilledWithTheOwnIDs) {
    useCancelOldest();
    rest(other_, 100, 10);
    OrderID own = restOwn(other_, 100, 20);

    OrderResult result = sendOwn(OrderType::GTC, 100, 50);

    expectResult(result, OrderState::partiallyFilled, CancelReason::none, 10, 40);
    EXPECT_EQ(result.selfTradeCancelledIDs, (IDs {own}));
}

TEST_P(OrderResultTest, CancelOldestIOCRemainder_CancelledUnfilledWithTheOwnIDs) {
    useCancelOldest();
    rest(other_, 100, 10);
    OrderID own = restOwn(other_, 100, 20);

    OrderResult result = sendOwn(OrderType::IOC, 100, 50);

    expectResult(result, OrderState::cancelled, CancelReason::unfilled, 10, 0);
    EXPECT_EQ(result.selfTradeCancelledIDs, (IDs {own}));
}

// --------------------------
// Modify: nothing replaced
// --------------------------
TEST_P(OrderResultTest, ModifyNoOpOnAnUntouchedOrder_NewOrder) {
    OrderID id = rest(side_, 100, 50);

    OrderResult result = modify(id, 100, 50);

    EXPECT_EQ(result.orderID, id);
    EXPECT_EQ(result.replacedOrderID, 0u);
    expectResult(result, OrderState::newOrder, CancelReason::none, 0, 50);
}

TEST_P(OrderResultTest, ModifyShrinkOnAnUntouchedOrder_NewOrder) {
    OrderID id = rest(side_, 100, 50);

    OrderResult result = modify(id, 100, 30);

    EXPECT_EQ(result.orderID, id);
    EXPECT_EQ(result.replacedOrderID, 0u);
    expectResult(result, OrderState::newOrder, CancelReason::none, 0, 30);
}

TEST_P(OrderResultTest, ModifyNoOpOnAPartlyTradedOrder_PartiallyFilled) {
    OrderID id = rest(side_, 100, 50);
    add(OrderType::IOC, other_, 100, 20);

    OrderResult result = modify(id, 100, 30);

    EXPECT_EQ(result.orderID, id);
    EXPECT_EQ(result.replacedOrderID, 0u);
    expectResult(result, OrderState::partiallyFilled, CancelReason::none, 20, 30);
}

TEST_P(OrderResultTest, ModifyShrinkOnAPartlyTradedOrder_PartiallyFilled) {
    OrderID id = rest(side_, 100, 50);
    add(OrderType::IOC, other_, 100, 20);

    OrderResult result = modify(id, 100, 10);

    EXPECT_EQ(result.orderID, id);
    EXPECT_EQ(result.replacedOrderID, 0u);
    expectResult(result, OrderState::partiallyFilled, CancelReason::none, 20, 10);
}

// --------------------------
// Modify: replaced
// --------------------------
TEST_P(OrderResultTest, ModifyReplaceThatRests_NewIDAndNewOrder) {
    OrderID id = rest(side_, 100, 50);

    OrderResult result = modify(id, 99, 50);

    EXPECT_NE(result.orderID, id);
    EXPECT_EQ(result.replacedOrderID, id);
    expectResult(result, OrderState::newOrder, CancelReason::none, 0, 50);
}

TEST_P(OrderResultTest, ModifyReplaceThatTradesPart_PartiallyFilled) {
    OrderID id = rest(side_, 50, 30);
    rest(other_, 100, 20);

    OrderResult result = modify(id, 100, 30);

    EXPECT_EQ(result.replacedOrderID, id);
    expectResult(result, OrderState::partiallyFilled, CancelReason::none, 20, 10);
}

TEST_P(OrderResultTest, ModifyReplaceOfAPartlyTradedOrder_CountsOnlyTheNewOrdersTrades) {
    OrderID id = rest(side_, 50, 40);
    add(OrderType::IOC, other_, 50, 10);
    rest(other_, 100, 5);

    OrderResult result = modify(id, 100, 30);

    EXPECT_EQ(result.replacedOrderID, id);
    expectResult(result, OrderState::partiallyFilled, CancelReason::none, 5, 25);
}

TEST_P(OrderResultTest, ModifyReplaceThatFillsCompletely_Filled) {
    OrderID id = rest(side_, 50, 30);
    rest(other_, 100, 30);

    OrderResult result = modify(id, 100, 30);

    EXPECT_EQ(result.replacedOrderID, id);
    expectResult(result, OrderState::filled, CancelReason::none, 30, 0);
}

TEST_P(OrderResultTest, ModifyReplaceStoppedByItsOwnOrder_CancelledSelfTrade) {
    OrderID id = restOwn(side_, 50, 30);
    restOwn(other_, 100, 20);

    OrderResult result = modify(id, 100, 30);

    EXPECT_EQ(result.replacedOrderID, id);
    expectResult(result, OrderState::cancelled, CancelReason::selfTrade, 0, 0);
}

TEST_P(OrderResultTest, ModifyReplaceStoppedAfterTradingPart_CancelledSelfTradeWithWhatFilled) {
    OrderID id = restOwn(side_, 50, 30);
    rest(other_, 100, 10);
    restOwn(other_, 100, 20);

    OrderResult result = modify(id, 100, 30);

    EXPECT_EQ(result.replacedOrderID, id);
    expectResult(result, OrderState::cancelled, CancelReason::selfTrade, 10, 0);
}

// --------------------------
// Cancel
// --------------------------
TEST_P(OrderResultTest, CancelOfAnUntouchedOrder_CancelledRequested) {
    OrderID id = rest(side_, 100, 50);

    OrderResult result = cancel(id);

    EXPECT_EQ(result.orderID, id);
    expectResult(result, OrderState::cancelled, CancelReason::requested, 0, 0);
    EXPECT_EQ(result.rejectReason, RejectReason::none);
    EXPECT_EQ(result.replacedOrderID, 0u);
    EXPECT_TRUE(result.trades.empty());
    EXPECT_TRUE(result.selfTradeCancelledIDs.empty());
}

TEST_P(OrderResultTest, CancelWithAReason_ReportsThatReason) {
    for (CancelReason reason : {CancelReason::requested, CancelReason::expired, CancelReason::replaced}) {
        OrderID id = rest(side_, 100, 50);

        OrderResult result = cancel(id, reason);

        EXPECT_EQ(result.orderID, id);
        expectResult(result, OrderState::cancelled, reason, 0, 0);
    }
}

TEST_P(OrderResultTest, CancelOfAPartlyTradedOrder_FilledIsWhatTraded) {
    OrderID id = rest(side_, 100, 50);
    add(OrderType::IOC, other_, 100, 20);

    expectResult(cancel(id), OrderState::cancelled, CancelReason::requested, 20, 0);
}

TEST_P(OrderResultTest, CancelOfARemainderThatTradedOnArrival_FilledIsWhatTraded) {
    rest(other_, 100, 30);
    OrderID id = rest(side_, 100, 100);

    expectResult(cancel(id), OrderState::cancelled, CancelReason::requested, 30, 0);
}

TEST_P(OrderResultTest, CancelOfAShrunkOrderThatTradedBefore_FilledIsOnlyWhatTraded) {
    OrderID id = rest(side_, 100, 250);
    add(OrderType::IOC, other_, 100, 50);
    modify(id, 100, 100);

    expectResult(cancel(id), OrderState::cancelled, CancelReason::requested, 50, 0);
}

TEST_P(OrderResultTest, CancelOfAShrunkOrderThatNeverTraded_FilledIsZero) {
    OrderID id = rest(side_, 100, 250);
    modify(id, 100, 100);

    expectResult(cancel(id), OrderState::cancelled, CancelReason::requested, 0, 0);
}

TEST_P(OrderResultTest, CancelOfAPartlyTradedOrderWithAReason_KeepsBothReports) {
    OrderID id = rest(side_, 100, 50);
    add(OrderType::IOC, other_, 100, 20);

    expectResult(cancel(id, CancelReason::expired), OrderState::cancelled, CancelReason::expired, 20, 0);
}

TEST_P(OrderResultTest, CancelOf8BillionAfter3BillionTraded_FilledIsExact) {
    OrderID id = rest(side_, 100, 8'000'000'000);
    add(OrderType::IOC, other_, 100, 3'000'000'000);

    expectResult(cancel(id), OrderState::cancelled, CancelReason::requested, 3'000'000'000, 0);
}

// --------------------------
// Reject reason
// --------------------------
TEST_P(OrderResultTest, AcceptedAdds_ReportNoRejectReason) {
    rest(other_, 100, 60);

    EXPECT_EQ(add(OrderType::GTC, side_, 90, 50).rejectReason, RejectReason::none);

    OrderResult ioc = add(OrderType::IOC, side_, 100, 10);
    EXPECT_EQ(ioc.rejectReason, RejectReason::none);
    EXPECT_EQ(ioc.filledQuantity, 10u);

    OrderResult fok = add(OrderType::FOK, side_, 100, 10);
    EXPECT_EQ(fok.rejectReason, RejectReason::none);
    EXPECT_EQ(fok.filledQuantity, 10u);

    EXPECT_EQ(sendMarket(10).rejectReason, RejectReason::none);
    EXPECT_EQ(add(OrderType::GTC, side_, 100, 50).rejectReason, RejectReason::none);
}

TEST_P(OrderResultTest, FilledAndSelfTradeAdds_ReportNoRejectReason) {
    rest(other_, 100, 20);
    EXPECT_EQ(add(OrderType::FOK, side_, 100, 20).rejectReason, RejectReason::none);

    restOwn(other_, 100, 20);
    EXPECT_EQ(sendOwn(OrderType::GTC, 100, 50).rejectReason, RejectReason::none);
}

TEST_P(OrderResultTest, ModifyResults_ReportNoRejectReason) {
    OrderID id = rest(side_, 100, 50);

    EXPECT_EQ(modify(id, 100, 30).rejectReason, RejectReason::none);
    EXPECT_EQ(modify(id, 99, 30).rejectReason, RejectReason::none);
}

TEST_P(OrderResultTest, RejectedAdd_ReportsRejectedWithItsReason) {
    OrderResult badPrice = book_.addOrder(ownerOf(side_), OrderType::GTC, side_, 0, 50);
    OrderResult noQuantity = add(OrderType::GTC, side_, 100, 0);
    OrderResult noMarketQuantity = sendMarket(0);

    EXPECT_EQ(badPrice.state, OrderState::rejected);
    EXPECT_EQ(badPrice.rejectReason, RejectReason::priceBelowMinimum);
    EXPECT_EQ(noQuantity.state, OrderState::rejected);
    EXPECT_EQ(noQuantity.rejectReason, RejectReason::zeroQuantity);
    EXPECT_EQ(noMarketQuantity.state, OrderState::rejected);
    EXPECT_EQ(noMarketQuantity.rejectReason, RejectReason::zeroQuantity);
}
