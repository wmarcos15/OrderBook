#include <gtest/gtest.h>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>
#include "orderbook/events.hpp"
#include "orderbook/orderbook.hpp"
#include "orderbook/types.hpp"
#include "feed_copy.hpp"
#include "test_utils.hpp"

using namespace orderbook;
using namespace orderbook::test;

// OWNER sits on both sides of the book, so that its orders can trade with each other
constexpr OwnerID OWNER = 10;

constexpr BookConfig FEED_ON {1, 1, 100'000, SelfTradePolicy::cancelNewest, 65'536, true};
constexpr BookConfig FEED_OFF {1, 1, 100'000, SelfTradePolicy::cancelNewest, 65'536, false};
constexpr BookConfig SMALL_WINDOW {1, 1, 100'000, SelfTradePolicy::cancelNewest, 64, true};

using Events = std::vector<BookEvent>;
using Changes = std::vector<Change>;
using Sequences = std::vector<std::uint64_t>;

// The incoming orders are on side_ and the resting ones on the other side
class FeedTest : public SidedBookTest {
private:
    OrderID second_ {0};
    OrderID third_ {0};

protected:
    FeedTest() : SidedBookTest(FEED_ON) {}
    explicit FeedTest(const BookConfig& config) : SidedBookTest(config) {}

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

    CancelResult cancel(OrderID id, CancelReason reason = CancelReason::requested) {
        return book_.cancelOrder(id, reason);
    }

    void useCancelOldest() {
        book_.setSelfTradePolicy(OWNER, SelfTradePolicy::cancelOldest);
    }

    Events events() const {
        std::span<const BookEvent> announced = book_.events();
        return {announced.begin(), announced.end()};
    }

    Changes changes() const {
        Changes found;
        for (const BookEvent& event : book_.events())
            found.push_back(event.change);
        return found;
    }

    Sequences sequences() const {
        Sequences found;
        for (const BookEvent& event : book_.events())
            found.push_back(event.sequence);
        return found;
    }

    Added added(OrderID id, Quantity quantity, Price price, Side side, OrderID replaced = 0) const {
        return {id, quantity, replaced, at(price), ownerOf(side), side};
    }

    Executed executed(OrderID resting, OrderID incoming, Quantity quantity, Price price) const {
        return {resting, incoming, quantity, at(price), ownerOf(other_), ownerOf(side_)};
    }

    static const std::vector<Added>& ordersOn(const BookSnapshot& snapshot, Side side) {
        return (side == Side::buy) ? snapshot.bids : snapshot.asks;
    }

    // With playSecondHalf, every kind of call
    void playFirstHalf() {
        rest(side_, 100, 50);
        second_ = rest(side_, 100, 30);
        third_ = rest(side_, 99, 40);
        rest(other_, 105, 20);
        rest(other_, 106, 10);
        restOwn(other_, 107, 15);

        add(OrderType::IOC, other_, 100, 60);
        modify(third_, 99, 25);
    }

    // cancelOldest cancels the OWNER order of the first half
    void playSecondHalf() {
        useCancelOldest();
        sendOwn(OrderType::GTC, 108, 40);
        OrderID replaced = modify(second_, 108, 20).orderID;
        cancel(third_, CancelReason::expired);
        book_.addMarketOrder(ownerOf(other_), other_, 5);

        add(OrderType::FOK, other_, 50, 1'000);
        add(OrderType::GTC, side_, 100, 0);
        modify(999, 100, 10);
        cancel(999);
        cancel(replaced);
    }
};

class FeedOffTest : public FeedTest {
protected:
    FeedOffTest() : FeedTest(FEED_OFF) {}
};

class SnapshotTest : public FeedTest {
protected:
    SnapshotTest() : FeedTest(SMALL_WINDOW) {}
};

INSTANTIATE_FOR_BOTH_SIDES(FeedTest);
INSTANTIATE_FOR_BOTH_SIDES(FeedOffTest);
INSTANTIATE_FOR_BOTH_SIDES(SnapshotTest);

// --------------------------
// Feed off
// --------------------------
TEST_P(FeedOffTest, EveryKindOfCall_AnnouncesNothing) {
    useCancelOldest();
    OrderID id = rest(side_, 100, 50);
    rest(other_, 105, 20);
    restOwn(other_, 106, 10);

    add(OrderType::IOC, side_, 105, 20);
    add(OrderType::FOK, side_, 106, 1'000);
    sendMarket(5);
    sendOwn(OrderType::GTC, 106, 10);
    modify(id, 100, 30);
    OrderID replaced = modify(id, 99, 30).orderID;
    cancel(replaced);
    cancel(999);
    add(OrderType::GTC, side_, 100, 0);

    EXPECT_TRUE(book_.events().empty());
}

TEST_P(FeedOffTest, ClearEvents_StaysEmpty) {
    rest(side_, 100, 50);

    book_.clearEvents();

    EXPECT_TRUE(book_.events().empty());
}

// --------------------------
// Added
// --------------------------
TEST_P(FeedTest, GTCThatRests_AnnouncesAdded) {
    OrderID id = rest(side_, 100, 50);

    EXPECT_EQ(events(), (Events {{1, added(id, 50, 100, side_)}}));
}

TEST_P(FeedTest, GTCWithARemainder_AnnouncesTheTradeAndThenTheRemainderAdded) {
    OrderID resting = rest(other_, 100, 20);
    book_.clearEvents();

    OrderResult result = add(OrderType::GTC, side_, 100, 50);

    EXPECT_EQ(changes(), (Changes {executed(resting, result.orderID, 20, 100),
                                   added(result.orderID, 30, 100, side_)}));
}

TEST_P(FeedTest, OrdersOfAnOwner_AnnounceThatOwnerAndSide) {
    OrderID id = restOwn(side_, 100, 50);

    EXPECT_EQ(changes(), (Changes {Added {id, 50, 0, at(100), OWNER, side_}}));
}

// --------------------------
// Executed
// --------------------------
TEST_P(FeedTest, Trade_AnnouncesExecutedAtTheRestingPrice) {
    OrderID resting = rest(other_, 100, 50);
    book_.clearEvents();

    OrderResult result = add(OrderType::IOC, side_, 105, 20);

    EXPECT_EQ(events(), (Events {{2, executed(resting, result.orderID, 20, 100)}}));
}

TEST_P(FeedTest, TradeBetweenOwners_AnnouncesBothOwners) {
    OrderID resting = restOwn(other_, 100, 50);
    book_.clearEvents();

    OrderResult result = add(OrderType::IOC, side_, 100, 20);

    EXPECT_EQ(changes(), (Changes {Executed {resting, result.orderID, 20, at(100), OWNER, ownerOf(side_)}}));
}

TEST_P(FeedTest, SweepOverSeveralOrders_AnnouncesOneExecutedPerTrade) {
    OrderID first = rest(other_, 100, 10);
    OrderID second = rest(other_, 100, 10);
    OrderID third = rest(other_, 101, 10);
    book_.clearEvents();

    OrderResult result = add(OrderType::IOC, side_, 101, 25);

    EXPECT_EQ(changes(), (Changes {executed(first, result.orderID, 10, 100),
                                   executed(second, result.orderID, 10, 100),
                                   executed(third, result.orderID, 5, 101)}));
}

TEST_P(FeedTest, RestingOrderThatFills_OnlyGetsExecuted) {
    OrderID resting = rest(other_, 100, 20);
    book_.clearEvents();

    OrderResult result = add(OrderType::IOC, side_, 100, 20);

    EXPECT_EQ(changes(), (Changes {executed(resting, result.orderID, 20, 100)}));
}

TEST_P(FeedTest, RestingOrderThatPartlyFills_StaysAndLaterCancelShowsWhatIsLeft) {
    OrderID resting = rest(other_, 100, 50);
    add(OrderType::IOC, side_, 100, 20);
    book_.clearEvents();

    cancel(resting);

    EXPECT_EQ(changes(), (Changes {Cancelled {resting, 30, CancelReason::requested}}));
}

TEST_P(FeedTest, MarketOrder_AnnouncesExecutedAndNoRemainder) {
    OrderID resting = rest(other_, 100, 20);
    book_.clearEvents();

    OrderResult result = sendMarket(50);

    EXPECT_EQ(changes(), (Changes {executed(resting, result.orderID, 20, 100)}));
}

TEST_P(FeedTest, FOKThatFills_AnnouncesExecutedOnly) {
    OrderID first = rest(other_, 100, 20);
    OrderID second = rest(other_, 100, 40);
    book_.clearEvents();

    OrderResult result = add(OrderType::FOK, side_, 100, 50);

    EXPECT_EQ(changes(), (Changes {executed(first, result.orderID, 20, 100),
                                   executed(second, result.orderID, 30, 100)}));
}

// --------------------------
// Cancelled
// --------------------------
TEST_P(FeedTest, Cancel_AnnouncesCancelledWithTheRemainingQuantity) {
    OrderID id = rest(side_, 100, 50);

    cancel(id);

    EXPECT_EQ(events().back(), (BookEvent {2, Cancelled {id, 50, CancelReason::requested}}));
}

TEST_P(FeedTest, CancelOfAPartlyTradedOrder_AnnouncesWhatIsLeft) {
    OrderID id = rest(side_, 100, 50);
    add(OrderType::IOC, other_, 100, 20);
    book_.clearEvents();

    cancel(id);

    EXPECT_EQ(changes(), (Changes {Cancelled {id, 30, CancelReason::requested}}));
}

TEST_P(FeedTest, CancelWithAReason_AnnouncesThatReason) {
    for (CancelReason reason : {CancelReason::requested, CancelReason::expired, CancelReason::replaced}) {
        OrderID id = rest(side_, 100, 50);
        book_.clearEvents();

        cancel(id, reason);

        EXPECT_EQ(changes(), (Changes {Cancelled {id, 50, reason}}));
    }
}

TEST_P(FeedTest, CancelOldestSelfTrade_AnnouncesCancelledSelfTradeAndThenAdded) {
    useCancelOldest();
    OrderID own = restOwn(other_, 100, 20);
    book_.clearEvents();

    OrderResult result = sendOwn(OrderType::GTC, 100, 50);

    EXPECT_EQ(changes(), (Changes {Cancelled {own, 20, CancelReason::selfTrade},
                                   Added {result.orderID, 50, 0, at(100), OWNER, side_}}));
}

// --------------------------
// Reduced
// --------------------------
TEST_P(FeedTest, ModifyShrink_AnnouncesReducedWithTheRemovedQuantity) {
    OrderID id = rest(side_, 100, 50);

    modify(id, 100, 30);

    EXPECT_EQ(events().back(), (BookEvent {2, Reduced {id, 20}}));
    EXPECT_EQ(events().size(), 2u);
}

TEST_P(FeedTest, ModifyShrinkOfAPartlyTradedOrder_RemovesFromWhatIsLeft) {
    OrderID id = rest(side_, 100, 50);
    add(OrderType::IOC, other_, 100, 20);
    book_.clearEvents();

    modify(id, 100, 10);

    EXPECT_EQ(changes(), (Changes {Reduced {id, 20}}));
}

// --------------------------
// Replace
// --------------------------
TEST_P(FeedTest, ReplaceThatRests_AnnouncesCancelledReplacedAndThenAddedWithTheOldID) {
    OrderID id = rest(side_, 100, 50);
    book_.clearEvents();

    OrderResult result = modify(id, 99, 50);

    EXPECT_EQ(changes(), (Changes {Cancelled {id, 50, CancelReason::replaced},
                                   added(result.orderID, 50, 99, side_, id)}));
}

TEST_P(FeedTest, ReplaceWithMoreQuantityAtTheSamePrice_AnnouncesCancelledAndAdded) {
    OrderID id = rest(side_, 100, 50);
    book_.clearEvents();

    OrderResult result = modify(id, 100, 80);

    EXPECT_EQ(changes(), (Changes {Cancelled {id, 50, CancelReason::replaced},
                                   added(result.orderID, 80, 100, side_, id)}));
}

TEST_P(FeedTest, ReplaceThatCrossesAndRests_AnnouncesCancelledExecutedAndAdded) {
    OrderID id = rest(side_, 50, 30);
    OrderID resting = rest(other_, 100, 20);
    book_.clearEvents();

    OrderResult result = modify(id, 100, 30);

    EXPECT_EQ(changes(), (Changes {Cancelled {id, 30, CancelReason::replaced},
                                   executed(resting, result.orderID, 20, 100),
                                   added(result.orderID, 10, 100, side_, id)}));
}

TEST_P(FeedTest, ReplaceThatFills_AnnouncesCancelledAndExecutedOnly) {
    OrderID id = rest(side_, 50, 30);
    OrderID resting = rest(other_, 100, 30);
    book_.clearEvents();

    OrderResult result = modify(id, 100, 30);

    EXPECT_EQ(changes(), (Changes {Cancelled {id, 30, CancelReason::replaced},
                                   executed(resting, result.orderID, 30, 100)}));
}

TEST_P(FeedTest, ReplaceOfAPartlyTradedOrder_CancelsWhatIsLeft) {
    OrderID id = rest(side_, 100, 50);
    add(OrderType::IOC, other_, 100, 20);
    book_.clearEvents();

    OrderResult result = modify(id, 99, 40);

    EXPECT_EQ(changes(), (Changes {Cancelled {id, 30, CancelReason::replaced},
                                   added(result.orderID, 40, 99, side_, id)}));
}

TEST_P(FeedTest, ReplaceStoppedByItsOwnOrder_AnnouncesOnlyCancelledReplaced) {
    OrderID id = restOwn(side_, 90, 30);
    restOwn(other_, 100, 20);
    book_.clearEvents();

    modify(id, 100, 30);

    EXPECT_EQ(changes(), (Changes {Cancelled {id, 30, CancelReason::replaced}}));
    EXPECT_EQ(book_.getOrder(id), nullptr);
}

TEST_P(FeedTest, ReplaceStoppedAfterTradingPart_AnnouncesNoAdded) {
    OrderID id = restOwn(side_, 90, 30);
    OrderID resting = rest(other_, 100, 10);
    restOwn(other_, 100, 20);
    book_.clearEvents();

    OrderResult result = modify(id, 100, 30);

    EXPECT_EQ(changes(), (Changes {Cancelled {id, 30, CancelReason::replaced},
                                   Executed {resting, result.orderID, 10, at(100), ownerOf(other_), OWNER}}));
}

TEST_P(FeedTest, ReplaceThatCancelsOwnOrders_AnnouncesEveryChangeInOrder) {
    useCancelOldest();
    OrderID id = restOwn(side_, 90, 30);
    OrderID own = restOwn(other_, 100, 20);
    OrderID resting = rest(other_, 100, 10);
    book_.clearEvents();

    OrderResult result = modify(id, 100, 30);

    EXPECT_EQ(changes(), (Changes {Cancelled {id, 30, CancelReason::replaced},
                                   Cancelled {own, 20, CancelReason::selfTrade},
                                   Executed {resting, result.orderID, 10, at(100), ownerOf(other_), OWNER},
                                   Added {result.orderID, 20, id, at(100), OWNER, side_}}));
}

// --------------------------
// Nothing to announce
// --------------------------
TEST_P(FeedTest, RejectedRequests_AnnounceNothing) {
    OrderID id = rest(side_, 100, 50);
    book_.clearEvents();

    book_.addOrder(ownerOf(side_), OrderType::GTC, side_, 0, 50);
    add(OrderType::GTC, side_, 100, 0);
    sendMarket(0);
    cancel(999);
    modify(999, 100, 10);
    book_.modifyOrder(id, 0, 10);
    modify(id, 100, 0);

    EXPECT_TRUE(book_.events().empty());
}

TEST_P(FeedTest, ModifyToTheSamePriceAndQuantity_AnnouncesNothing) {
    OrderID id = rest(side_, 100, 50);
    book_.clearEvents();

    modify(id, 100, 50);

    EXPECT_TRUE(book_.events().empty());
}

TEST_P(FeedTest, IOCRemainder_AnnouncesNoAdded) {
    OrderID resting = rest(other_, 100, 20);
    book_.clearEvents();

    OrderResult result = add(OrderType::IOC, side_, 100, 50);

    EXPECT_EQ(changes(), (Changes {executed(resting, result.orderID, 20, 100)}));
}

TEST_P(FeedTest, IOCThatTradesNothing_AnnouncesNothing) {
    rest(other_, 101, 20);
    book_.clearEvents();

    add(OrderType::IOC, side_, 100, 50);

    EXPECT_TRUE(book_.events().empty());
}

TEST_P(FeedTest, MarketOrderOnAnEmptyBook_AnnouncesNothing) {
    sendMarket(50);

    EXPECT_TRUE(book_.events().empty());
}

TEST_P(FeedTest, KilledFOK_AnnouncesNothing) {
    rest(other_, 100, 20);
    book_.clearEvents();

    add(OrderType::FOK, side_, 100, 50);

    EXPECT_TRUE(book_.events().empty());
}

TEST_P(FeedTest, CancelNewestStoppedAfterATrade_AnnouncesOnlyTheTrade) {
    OrderID resting = rest(other_, 100, 30);
    restOwn(other_, 100, 30);
    book_.clearEvents();

    OrderResult result = sendOwn(OrderType::GTC, 100, 50);

    EXPECT_EQ(changes(), (Changes {Executed {resting, result.orderID, 30, at(100), ownerOf(other_), OWNER}}));
}

TEST_P(FeedTest, CancelNewestStoppedAtOnce_AnnouncesNothing) {
    restOwn(other_, 100, 30);
    book_.clearEvents();

    sendOwn(OrderType::GTC, 100, 50);
    sendOwn(OrderType::FOK, 100, 10);

    EXPECT_TRUE(book_.events().empty());
}

// --------------------------
// Order of the messages
// --------------------------
TEST_P(FeedTest, SweepWithARestingRemainder_AnnouncesTradesInOrderAndThenAdded) {
    OrderID first = rest(other_, 100, 10);
    OrderID second = rest(other_, 101, 10);
    book_.clearEvents();

    OrderResult result = add(OrderType::GTC, side_, 101, 35);

    EXPECT_EQ(events(), (Events {{3, executed(first, result.orderID, 10, 100)},
                                 {4, executed(second, result.orderID, 10, 101)},
                                 {5, added(result.orderID, 15, 101, side_)}}));
}

TEST_P(FeedTest, CancelOldestMidSweep_AnnouncesTheCancelBetweenTheTrades) {
    useCancelOldest();
    OrderID first = rest(other_, 100, 10);
    OrderID own = restOwn(other_, 100, 10);
    OrderID last = rest(other_, 100, 10);
    book_.clearEvents();

    OrderResult result = sendOwn(OrderType::GTC, 100, 25);

    OwnerID resting = ownerOf(other_);
    EXPECT_EQ(changes(), (Changes {Executed {first, result.orderID, 10, at(100), resting, OWNER},
                                   Cancelled {own, 10, CancelReason::selfTrade},
                                   Executed {last, result.orderID, 10, at(100), resting, OWNER},
                                   Added {result.orderID, 5, 0, at(100), OWNER, side_}}));
}

// --------------------------
// Sequence numbers
// --------------------------
TEST_P(FeedTest, Sequence_StartsAtOneAndRisesByOnePerMessage) {
    OrderID id = rest(side_, 100, 50);
    add(OrderType::IOC, other_, 100, 20);
    modify(id, 100, 10);
    OrderID replaced = modify(id, 99, 10).orderID;
    cancel(replaced);

    EXPECT_EQ(sequences(), (Sequences {1, 2, 3, 4, 5, 6}));
}

TEST_P(FeedTest, Sequence_IsNotUsedByRequestsThatAnnounceNothing) {
    OrderID id = rest(side_, 100, 50);

    cancel(999);
    modify(id, 100, 50);
    add(OrderType::IOC, side_, 100, 20);
    rest(other_, 120, 10);

    EXPECT_EQ(sequences(), (Sequences {1, 2}));
}

TEST_P(FeedTest, ClearEvents_EmptiesTheEventsAndKeepsTheNumbering) {
    rest(side_, 100, 50);
    rest(side_, 99, 50);

    book_.clearEvents();

    EXPECT_TRUE(book_.events().empty());
    OrderID id = rest(side_, 98, 50);
    EXPECT_EQ(events(), (Events {{3, added(id, 50, 98, side_)}}));
}

TEST_P(FeedTest, ClearEventsTwice_KeepsTheNumbering) {
    rest(side_, 100, 50);
    book_.clearEvents();
    book_.clearEvents();

    OrderID id = rest(side_, 99, 50);

    EXPECT_EQ(events(), (Events {{2, added(id, 50, 99, side_)}}));
}

// --------------------------
// Snapshot
// --------------------------
TEST_P(SnapshotTest, EmptyBook_HasNoOrdersAndSequenceZero) {
    BookSnapshot snapshot = book_.getSnapshot();

    EXPECT_EQ(snapshot.sequence, 0u);
    EXPECT_TRUE(snapshot.bids.empty());
    EXPECT_TRUE(snapshot.asks.empty());
}

TEST_P(SnapshotTest, Orders_AreBestLevelFirstAndInQueueOrder) {
    OrderID lowest = rest(side_, 10, 5);
    OrderID first = rest(side_, 100, 50);
    OrderID lower = rest(side_, 99, 40);
    OrderID second = rest(side_, 100, 30);

    BookSnapshot snapshot = book_.getSnapshot();

    EXPECT_EQ(ordersOn(snapshot, side_), (std::vector<Added> {added(first, 50, 100, side_),
                                                              added(second, 30, 100, side_),
                                                              added(lower, 40, 99, side_),
                                                              added(lowest, 5, 10, side_)}));
    EXPECT_TRUE(ordersOn(snapshot, other_).empty());
}

TEST_P(SnapshotTest, OrdersFarOutsideTheWindow_AreKeptInOrder) {
    OrderID upper = rest(side_, 50'000, 10);
    OrderID lower = rest(side_, 20, 20);
    OrderID lowest = rest(side_, 10, 30);
    OrderID best = rest(side_, 50'001, 40);

    BookSnapshot snapshot = book_.getSnapshot();

    EXPECT_EQ(ordersOn(snapshot, side_), (std::vector<Added> {added(best, 40, 50'001, side_),
                                                              added(upper, 10, 50'000, side_),
                                                              added(lower, 20, 20, side_),
                                                              added(lowest, 30, 10, side_)}));
}

TEST_P(SnapshotTest, BothSides_AreReported) {
    OrderID mine = rest(side_, 100, 50);
    OrderID theirs = rest(other_, 101, 20);

    BookSnapshot snapshot = book_.getSnapshot();

    EXPECT_EQ(ordersOn(snapshot, side_), (std::vector<Added> {added(mine, 50, 100, side_)}));
    EXPECT_EQ(ordersOn(snapshot, other_), (std::vector<Added> {added(theirs, 20, 101, other_)}));
}

TEST_P(SnapshotTest, PartlyTradedAndShrunkOrders_ReportTheirRemainingQuantity) {
    OrderID traded = rest(side_, 100, 50);
    OrderID shrunk = rest(side_, 99, 50);
    add(OrderType::IOC, other_, 100, 20);
    modify(shrunk, 99, 10);

    BookSnapshot snapshot = book_.getSnapshot();

    EXPECT_EQ(ordersOn(snapshot, side_), (std::vector<Added> {added(traded, 30, 100, side_),
                                                              added(shrunk, 10, 99, side_)}));
}

TEST_P(SnapshotTest, ReplacedOrder_HasNoReplacedOrderID) {
    OrderID id = rest(side_, 100, 50);

    OrderResult result = modify(id, 99, 50);

    EXPECT_EQ(ordersOn(book_.getSnapshot(), side_), (std::vector<Added> {added(result.orderID, 50, 99, side_)}));
}

TEST_P(SnapshotTest, Sequence_IsTheLastAnnouncedAndSurvivesClearEvents) {
    rest(side_, 100, 50);
    add(OrderType::IOC, other_, 100, 20);
    EXPECT_EQ(book_.getSnapshot().sequence, 2u);

    book_.clearEvents();

    EXPECT_EQ(book_.getSnapshot().sequence, 2u);
}

TEST_P(FeedOffTest, Snapshot_ReportsTheOrdersWithSequenceZero) {
    OrderID id = rest(side_, 100, 50);
    rest(other_, 105, 20);
    add(OrderType::IOC, other_, 100, 20);

    BookSnapshot snapshot = book_.getSnapshot();

    EXPECT_EQ(snapshot.sequence, 0u);
    EXPECT_EQ(ordersOn(snapshot, side_), (std::vector<Added> {added(id, 30, 100, side_)}));
    EXPECT_EQ(ordersOn(snapshot, other_).size(), 1u);
}

TEST_P(SnapshotTest, MovedFromBook_HasEmptySides) {
    rest(side_, 100, 50);
    rest(other_, 105, 20);

    OrderBook target(std::move(book_));

    BookSnapshot snapshot = book_.getSnapshot();
    EXPECT_TRUE(snapshot.bids.empty());
    EXPECT_TRUE(snapshot.asks.empty());
    EXPECT_EQ(target.getSnapshot().bids.size() + target.getSnapshot().asks.size(), 2u);
}

TEST_P(SnapshotTest, MoveAssignment_CarriesTheEventsAndTheSequence) {
    rest(side_, 100, 50);
    rest(other_, 105, 20);
    Events before = events();
    OrderBook target(FEED_ON);
    target.addOrder(BUYER, OrderType::GTC, Side::buy, 40, 5);

    target = std::move(book_);

    EXPECT_EQ(Events(target.events().begin(), target.events().end()), before);
    EXPECT_EQ(target.getSnapshot().sequence, 2u);
    OrderID next = target.addOrder(BUYER, OrderType::GTC, Side::buy, 30, 5).orderID;
    EXPECT_EQ(next, 3u);
    EXPECT_EQ(target.events().back().sequence, 3u);
}

TEST_P(SnapshotTest, MoveConstruction_CarriesTheEventsAndTheSequence) {
    rest(side_, 100, 50);
    rest(other_, 105, 20);
    Events before = events();

    OrderBook target(std::move(book_));

    EXPECT_EQ(Events(target.events().begin(), target.events().end()), before);
    EXPECT_EQ(target.getSnapshot().sequence, 2u);
    OrderID next = target.addOrder(BUYER, OrderType::GTC, Side::buy, 30, 5).orderID;
    EXPECT_EQ(next, 3u);
    EXPECT_EQ(target.events().back().sequence, 3u);
}

// --------------------------
// Rebuilding the book from the feed
// --------------------------
TEST_P(FeedTest, SnapshotAndTheEventsAfterIt_RebuildTheBook) {
    playFirstHalf();
    BookCopy copy(book_.getSnapshot());
    book_.clearEvents();

    playSecondHalf();

    for (const BookEvent& event : book_.events())
        copy.apply(event);
    EXPECT_EQ(copy.snapshot(), book_.getSnapshot());
}

TEST_P(FeedTest, EmptySnapshotAndAllTheEvents_RebuildTheBook) {
    BookCopy copy(book_.getSnapshot());

    playFirstHalf();
    playSecondHalf();

    for (const BookEvent& event : book_.events())
        copy.apply(event);
    EXPECT_EQ(copy.snapshot(), book_.getSnapshot());
    EXPECT_FALSE(book_.empty());
}
