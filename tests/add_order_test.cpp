#include <gtest/gtest.h>
#include <cstddef>
#include <limits>
#include <stdexcept>
#include "orderbook/orderbook.hpp"
#include "orderbook/types.hpp"
#include "test_utils.hpp"

using namespace orderbook;
using namespace orderbook::test;

class AddOrderTest : public SidedBookTest {};

INSTANTIATE_FOR_BOTH_SIDES(AddOrderTest);

// --------------------------
// Resting
// --------------------------
TEST_P(AddOrderTest, EmptyBook_RestsAsTheBestOfItsSide) {
    OrderResult result = add(OrderType::GTC, side_, 100, 250);

    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(result.state, OrderState::newOrder);
    EXPECT_EQ(result.cancelReason, CancelReason::none);
    EXPECT_EQ(result.filledQuantity, 0u);
    EXPECT_EQ(result.restingQuantity, 250u);
    EXPECT_TRUE(result.selfTradeCancelledIDs.empty());
    EXPECT_FALSE(book_.empty());
    EXPECT_EQ(book_.size(), 1u);
    expectBest(side_, result.orderID);
    EXPECT_EQ(best(other_), nullptr);
    expectLevel(side_, 100, 250, 1);
}

TEST_P(AddOrderTest, EmptyBook_OrderCanBeReadBack) {
    OrderID id = rest(side_, 100, 250);

    const Order* order = book_.getOrder(id);
    ASSERT_NE(order, nullptr);
    EXPECT_EQ(order->getID(), id);
    EXPECT_EQ(order->getOwnerID(), ownerOf(side_));
    EXPECT_EQ(order->getType(), OrderType::GTC);
    EXPECT_EQ(order->getSide(), side_);
    EXPECT_EQ(order->getPrice(), at(100));
    EXPECT_EQ(order->getStartQuantity(), 250u);
    EXPECT_EQ(order->getRemainingQuantity(), 250u);
    EXPECT_FALSE(order->isFilled());
}

TEST_P(AddOrderTest, PartiallyFilled_OnlyTheRemainderRests) {
    rest(other_, 100, 30);

    OrderID id = rest(side_, 100, 50);

    const Order* order = book_.getOrder(id);
    ASSERT_NE(order, nullptr);
    EXPECT_EQ(order->getOwnerID(), ownerOf(side_));
    EXPECT_EQ(order->getType(), OrderType::GTC);
    EXPECT_EQ(order->getSide(), side_);
    EXPECT_EQ(order->getPrice(), at(100));
    EXPECT_EQ(order->getStartQuantity(), 50u);
    EXPECT_EQ(order->getRemainingQuantity(), 20u);
    expectLevel(side_, 100, 20, 1);
}

TEST_P(AddOrderTest, BetterPrice_BecomesBest) {
    rest(side_, 99, 50);

    OrderResult result = add(OrderType::GTC, side_, 100, 50);

    EXPECT_TRUE(result.trades.empty());
    expectBest(side_, result.orderID);
}

TEST_P(AddOrderTest, WorsePrice_BestStays) {
    OrderID bestID = rest(side_, 101, 50);

    rest(side_, 100, 50);

    expectBest(side_, bestID);
}

TEST_P(AddOrderTest, SamePrice_OlderStaysBestAndTotalsAccumulate) {
    OrderID older = rest(side_, 100, 100);

    rest(side_, 100, 50);

    expectBest(side_, older);
    expectLevel(side_, 100, 150, 2);
}

TEST_P(AddOrderTest, DifferentPrices_TotalsAreIndependent) {
    rest(side_, 100, 100);
    rest(side_, 99, 50);

    expectLevel(side_, 100, 100, 1);
    expectLevel(side_, 99, 50, 1);
}

TEST_P(AddOrderTest, InsideTheSpread_RestsAndTheOtherSideIsUntouched) {
    rest(side_, 90, 100);
    OrderID otherID = rest(other_, 105, 100);

    OrderResult result = add(OrderType::GTC, side_, 99, 50);

    EXPECT_TRUE(result.trades.empty());
    EXPECT_EQ(book_.size(), 3u);
    expectBest(side_, result.orderID);
    expectBest(other_, otherID);
    expectLevel(other_, 105, 100, 1);
}

// --------------------------
// Level queries
// --------------------------
TEST_P(AddOrderTest, LevelQueries_AskedForTheOtherSide_ReturnZero) {
    for (Price price : {1, 50, 5'000, 100'000})
        rest(side_, price, 8);

    for (Price price : {1, 50, 5'000, 100'000}) {
        expectLevel(side_, price, 8, 1);
        expectLevel(other_, price, 0, 0);
    }
}

// --------------------------
// Rejected
// --------------------------
TEST_P(AddOrderTest, QuantityOfZero_IsRejectedAndLeavesNoTrace) {
    rest(side_, 100, 10);
    rest(other_, 101, 10);
    Snapshot before = snapshotOf(book_);

    for (OrderType type : {OrderType::GTC, OrderType::IOC, OrderType::FOK})
        expectOrderRejected(add(type, side_, 101, 0), RejectReason::zeroQuantity);

    EXPECT_EQ(snapshotOf(book_), before);
    EXPECT_EQ(rest(side_, 99, 10), 3u);
}

TEST_P(AddOrderTest, IllegalPrice_IsRejectedAndLeavesNoTrace) {
    rest(side_, 100, 10);
    rest(other_, 101, 10);
    Snapshot before = snapshotOf(book_);

    for (OrderType type : {OrderType::GTC, OrderType::IOC, OrderType::FOK}) {
        for (Price price : {0, -1, 100'001})
            expectOrderRejected(add(type, side_, price, 10), rejectionFor(book_, at(price)));
    }

    EXPECT_EQ(snapshotOf(book_), before);
    EXPECT_EQ(rest(side_, 99, 10), 3u);
}

TEST_P(AddOrderTest, RejectedAdd_NextAcceptedOrderGetsTheIDItWouldHaveHad) {
    for (OrderType type : {OrderType::GTC, OrderType::IOC, OrderType::FOK}) {
        OrderID expected = rest(side_, 99, 1) + 1;

        expectOrderRejected(add(type, side_, 0, 10), rejectionFor(book_, at(0)));
        expectOrderRejected(add(type, side_, 100, 0), RejectReason::zeroQuantity);

        EXPECT_EQ(add(type, side_, 100, 10).orderID, expected);
    }
}

TEST_P(AddOrderTest, IllegalPriceAndZeroQuantity_ReportsThePrice) {
    for (OrderType type : {OrderType::GTC, OrderType::IOC, OrderType::FOK}) {
        expectOrderRejected(book_.addOrder(ownerOf(side_), type, side_, 0, 0), RejectReason::priceBelowMinimum);
        expectOrderRejected(book_.addOrder(ownerOf(side_), type, side_, 100'001, 0), RejectReason::priceAboveMaximum);
    }
}

// --------------------------
// Rejected with a tick above one
// --------------------------
constexpr Price LOWEST_PRICE = std::numeric_limits<Price>::min();
constexpr Price HIGHEST_PRICE = std::numeric_limits<Price>::max();

class AddOrderTickTest : public SidedBookTest {
protected:
    OrderID sideBest_ {0};
    OrderID otherBest_ {0};
    OrderID nextID_ {0};

    AddOrderTickTest() : SidedBookTest(BookConfig {5, 10, 100}) {}

    OrderResult send(OrderType type, Price price, Quantity quantity) {
        return book_.addOrder(ownerOf(side_), type, side_, price, quantity);
    }

    void restSome() {
        sideBest_ = rest(side_, 50, 10);
        rest(side_, 50, 5);
        rest(side_, 30, 7);
        otherBest_ = rest(other_, 60, 10);
        nextID_ = otherBest_ + 1;
    }

    // The prices are written as the book sees them, not mirrored
    void expectEveryTypeRejected(const Prices& prices, Quantity quantity, RejectReason reason) {
        Snapshot before = snapshotOf(book_);

        for (OrderType type : {OrderType::GTC, OrderType::IOC, OrderType::FOK})
            for (Price price : prices)
                expectOrderRejected(send(type, price, quantity), reason);

        EXPECT_EQ(snapshotOf(book_), before);
        expectBest(side_, sideBest_);
        expectBest(other_, otherBest_);
        expectLevel(side_, 50, 15, 2);
        expectLevel(side_, 30, 7, 1);
        expectLevel(other_, 60, 10, 1);
        EXPECT_EQ(rest(side_, 45, 1), nextID_++);
    }
};

INSTANTIATE_FOR_BOTH_SIDES(AddOrderTickTest);

TEST_P(AddOrderTickTest, PriceBelowMinimum_IsRejectedAndLeavesNoTrace) {
    restSome();

    expectEveryTypeRejected({5, 0, -5, LOWEST_PRICE}, 10, RejectReason::priceBelowMinimum);
}

TEST_P(AddOrderTickTest, PriceAboveMaximum_IsRejectedAndLeavesNoTrace) {
    restSome();

    expectEveryTypeRejected({105, 1'000, HIGHEST_PRICE}, 10, RejectReason::priceAboveMaximum);
}

TEST_P(AddOrderTickTest, PriceOffTick_IsRejectedAndLeavesNoTrace) {
    restSome();

    expectEveryTypeRejected({11, 14, 51, 99}, 10, RejectReason::priceOffTick);
}

TEST_P(AddOrderTickTest, QuantityOfZero_IsRejectedAndLeavesNoTrace) {
    restSome();

    expectEveryTypeRejected({10, 50, 60, 100}, 0, RejectReason::zeroQuantity);
}

TEST_P(AddOrderTickTest, IllegalPriceAndZeroQuantity_ReportsThePriceReason) {
    restSome();

    expectEveryTypeRejected({5, -5}, 0, RejectReason::priceBelowMinimum);
    expectEveryTypeRejected({105, HIGHEST_PRICE}, 0, RejectReason::priceAboveMaximum);
    expectEveryTypeRejected({11, 99}, 0, RejectReason::priceOffTick);
}

TEST_P(AddOrderTickTest, RejectedAdds_NextAcceptedOrderGetsTheIDItWouldHaveHad) {
    for (OrderType type : {OrderType::GTC, OrderType::IOC, OrderType::FOK}) {
        OrderID expected = rest(side_, 10, 1) + 1;

        expectOrderRejected(send(type, 11, 10), RejectReason::priceOffTick);
        expectOrderRejected(send(type, 105, 10), RejectReason::priceAboveMaximum);
        expectOrderRejected(send(type, 5, 10), RejectReason::priceBelowMinimum);
        expectOrderRejected(send(type, 15, 0), RejectReason::zeroQuantity);

        EXPECT_EQ(send(type, 15, 10).orderID, expected);
    }
}

// --------------------------
// Many orders
// --------------------------
// The pool and the table grow 4096 orders at a time
TEST_P(AddOrderTest, TenThousandLiveOrders_EachIsFoundAndCanBeCancelled) {
    constexpr OrderID ORDERS = 10'000;
    for (OrderID id {1}; id <= ORDERS; ++id)
        ASSERT_EQ(rest(side_, 1 + static_cast<Price>(id % 100), static_cast<Quantity>(id)), id);

    for (OrderID id {1}; id <= ORDERS; id += 2)
        book_.cancelOrder(id);

    EXPECT_EQ(book_.size(), ORDERS / 2);
    for (OrderID id {1}; id <= ORDERS; ++id) {
        const Order* order = book_.getOrder(id);
        ASSERT_EQ(order == nullptr, id % 2 == 1) << "order " << id;
        if (order == nullptr) continue;
        ASSERT_EQ(order->getID(), id);
        ASSERT_EQ(order->getRemainingQuantity(), id);
    }
}

TEST_P(AddOrderTest, TenThousandOrdersAtOnePrice_SweptInOrderOfArrival) {
    constexpr OrderID ORDERS = 10'000;
    for (OrderID id {1}; id <= ORDERS; ++id)
        rest(side_, 100, 1);

    OrderResult result = add(OrderType::IOC, other_, 100, ORDERS);

    ASSERT_EQ(result.trades.size(), ORDERS);
    for (OrderID id {1}; id <= ORDERS; ++id) {
        const Trade& trade = result.trades[id - 1];
        ASSERT_EQ((side_ == Side::buy) ? trade.bidID : trade.askID, id);
    }
    expectEmptyBook(book_);
}

// --------------------------
// Quantities above 2^32
// --------------------------
TEST_P(AddOrderTest, OrderOf5Billion_RestsAndReadsBackExactly) {
    OrderID id = rest(side_, 100, 5'000'000'000);

    const Order* order = book_.getOrder(id);
    ASSERT_NE(order, nullptr);
    EXPECT_EQ(order->getStartQuantity(), 5'000'000'000u);
    EXPECT_EQ(order->getRemainingQuantity(), 5'000'000'000u);
    expectLevel(side_, 100, 5'000'000'000, 1);
}

TEST_P(AddOrderTest, LargestQuantity_RestsAndTheLevelTotalEqualsIt) {
    constexpr Quantity LARGEST = std::numeric_limits<Quantity>::max();

    OrderID id = rest(side_, 100, LARGEST);

    ASSERT_NE(book_.getOrder(id), nullptr);
    EXPECT_EQ(book_.getOrder(id)->getRemainingQuantity(), LARGEST);
    expectLevel(side_, 100, LARGEST, 1);
}
