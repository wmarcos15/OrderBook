#include <gtest/gtest.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <utility>
#include "orderbook/detail/bench_counters.hpp"
#include "orderbook/orderbook.hpp"
#include "orderbook/types.hpp"
#include "feed_copy.hpp"
#include "reference_book.hpp"
#include "test_utils.hpp"

using namespace orderbook;
using namespace orderbook::test;

// What the run reached, to check that it hit the interesting cases
struct RunCounts {
    std::size_t trades {0};
    std::size_t emptyBooks {0};
    std::size_t killedOrders {0};
    std::size_t movedOrders {0};
    std::size_t cancelledNewest {0};
    std::size_t cancelledOldest {0};
    std::size_t rejected {0};
    std::size_t announced {0};
    std::size_t mostOrders {0};
    // The middle of the prices, in ticks, as far as it went down and up, and the total it travelled
    Price lowestMiddle {0};
    Price highestMiddle {0};
    std::int64_t travelled {0};
    std::uint64_t tableMoves {0};
    std::uint64_t overflowHits {0};
};

// Owners 1 to OWNERS, so that some trades would be with themselves
constexpr OwnerID OWNERS = 8;

// Prices are in a cluster mid-band, far away on their own side, or anywhere
struct RunConfig {
    BookConfig book;
    Price clusterTicks;
    Price gapTicks;
    OwnerID owners;
    unsigned seed;
    // Orders mostly rest away from the other side, so the book fills up
    bool large {false};
    // The most ticks the middle moves in a step, in a trend that flips now and then. 0 keeps it still
    Price driftTicks {0};
    Quantity quantityUnit {1};
};

class RandomRun {
private:
    RunConfig config_;
    OrderBook book_;
    ReferenceBook reference_;
    std::mt19937 generator_;
    OwnerID nextOwner_ {1};
    RunCounts counts_;
    Price middle_;
    Price trend_ {1};
    std::optional<BookCopy> copy_;
    std::size_t applied_ {0};
#ifdef ORDERBOOK_BENCH_COUNTERS
    detail::BenchCounters countersBefore_ {detail::benchCounters};
#endif

    template<typename Number>
    Number pick(Number from, Number to) {
        return std::uniform_int_distribution<Number>(from, to)(generator_);
    }

    bool chance(int percent) {
        return pick(0, 99) < percent;
    }

    Side pickSide() {
        return chance(50) ? Side::buy : Side::sell;
    }

    // With no owners set, every order has its own and nothing self trades
    OwnerID pickOwner() {
        return (config_.owners == 0) ? nextOwner_++ : pick<OwnerID>(1, config_.owners);
    }

    // A random walk of long trends, kept far enough from the band for the cluster and the gap
    void moveMiddle() {
        Price tick = config_.book.tickSize;
        Price margin = config_.clusterTicks + config_.gapTicks;
        Price lowest = config_.book.minPrice / tick + margin;
        Price highest = config_.book.maxPrice / tick - margin;
        Price before = middle_;

        if (chance(1)) trend_ = -trend_;
        middle_ += trend_ * pick<Price>(0, config_.driftTicks);
        if (middle_ < lowest || middle_ > highest) {
            middle_ = std::clamp(middle_, lowest, highest);
            trend_ = -trend_;
        }

        counts_.travelled += std::abs(middle_ - before);
        counts_.lowestMiddle = std::min(counts_.lowestMiddle, middle_);
        counts_.highestMiddle = std::max(counts_.highestMiddle, middle_);
    }

    Price pickPrice(Side side, bool anywhere) {
        Price tick = config_.book.tickSize;
        Price low = config_.book.minPrice / tick;
        Price high = config_.book.maxPrice / tick;
        Price middle = (config_.driftTicks == 0) ? low + (high - low) / 2 : middle_;

        int roll = anywhere ? 99 : pick(0, 99);
        int inCluster = config_.large ? 10 : 70;
        if (roll < inCluster) {
            low = middle - config_.clusterTicks;
            high = middle + config_.clusterTicks;
        } else if (roll < 95) {
            if (side == Side::buy) high = middle - config_.gapTicks;
            else low = middle + config_.gapTicks;
        }
        return pick(low, high) * tick;
    }

    OrderID pickID() {
        const auto& orders = reference_.orders();
        if (!orders.empty() && chance(85))
            return orders[pick<std::size_t>(0, orders.size() - 1)].id;
        return pick<OrderID>(0, reference_.nextID() + 5);
    }

    void compare(const OrderResult& actual, const OrderResult& expected) {
        ASSERT_EQ(actual.orderID, expected.orderID);
        ASSERT_EQ(actual.state, expected.state);
        ASSERT_EQ(actual.cancelReason, expected.cancelReason);
        ASSERT_EQ(actual.rejectReason, expected.rejectReason);
        ASSERT_TRUE(actual.cancelReason == CancelReason::none || actual.state == OrderState::cancelled);
        ASSERT_EQ(actual.filledQuantity, expected.filledQuantity);
        ASSERT_EQ(actual.restingQuantity, expected.restingQuantity);
        ASSERT_EQ(actual.replacedOrderID, expected.replacedOrderID);
        ASSERT_EQ(actual.selfTradeCancelledIDs, expected.selfTradeCancelledIDs);
        ASSERT_EQ(actual.trades.size(), expected.trades.size());
        for (std::size_t i {0}; i < expected.trades.size(); ++i) {
            const Trade& a = actual.trades[i];
            const Trade& e = expected.trades[i];
            ASSERT_EQ(a.bidID, e.bidID);
            ASSERT_EQ(a.askID, e.askID);
            ASSERT_EQ(a.price, e.price);
            ASSERT_EQ(a.quantity, e.quantity);
            ASSERT_EQ(a.bidOwner, e.bidOwner);
            ASSERT_EQ(a.askOwner, e.askOwner);
        }

        counts_.trades += expected.trades.size();
        if (expected.cancelReason == CancelReason::selfTrade) ++counts_.cancelledNewest;
        if (!expected.selfTradeCancelledIDs.empty()) ++counts_.cancelledOldest;
    }

    void compare(const CancelResult& actual, const CancelResult& expected) {
        ASSERT_EQ(actual.orderID, expected.orderID);
        ASSERT_EQ(actual.state, expected.state);
        ASSERT_EQ(actual.cancelReason, expected.cancelReason);
        ASSERT_EQ(actual.rejectReason, expected.rejectReason);
        ASSERT_EQ(actual.filledQuantity, expected.filledQuantity);
    }

    void addOrder() {
        int roll = pick(0, 99);
        OrderType type = (roll < 64) ? OrderType::GTC : (roll < 85) ? OrderType::IOC : OrderType::FOK;
        Side side = pickSide();
        OwnerID owner = pickOwner();
        Price price = pickPrice(side, false);
        Quantity quantity = pick<Quantity>(1, 30) * config_.quantityUnit;

        OrderResult expected = reference_.add(owner, type, side, price, quantity);
        compare(book_.addOrder(owner, type, side, price, quantity), expected);
        if (type == OrderType::FOK && expected.trades.empty()) ++counts_.killedOrders;
    }

    void addMarketOrder() {
        Side side = pickSide();
        OwnerID owner = pickOwner();
        Quantity quantity = pick<Quantity>(1, 60) * config_.quantityUnit;

        OrderResult expected = reference_.addMarket(owner, side, quantity);
        compare(book_.addMarketOrder(owner, side, quantity), expected);
    }

    void cancelOrder() {
        OrderID id = pickID();

        CancelReason reason = chance(50) ? CancelReason::requested : CancelReason::expired;

        CancelResult expected = reference_.cancel(id, reason);
        compare(book_.cancelOrder(id, reason), expected);
        ASSERT_EQ(book_.getOrder(id), nullptr);
    }

    void modifyOrder() {
        OrderID id = pickID();
        const Order* order = book_.getOrder(id);
        Price price = (order != nullptr && chance(30)) ? order->getPrice() : pickPrice(pickSide(), true);
        Quantity quantity = pick<Quantity>(1, 30) * config_.quantityUnit;

        OrderResult expected = reference_.modify(id, price, quantity);
        compare(book_.modifyOrder(id, price, quantity), expected);
        if (expected.state != OrderState::rejected && expected.orderID != id) ++counts_.movedOrders;
    }

    // The checks of the state after it see that nothing changed
    void sendSomethingIllegal() {
        // Above the band, unless that would overflow
        bool canGoAbove = config_.book.maxPrice <= std::numeric_limits<Price>::max() - config_.book.tickSize;
        Price price = (chance(50) && canGoAbove) ? config_.book.maxPrice + config_.book.tickSize : 0;
        expectOrderRejected(book_.addOrder(1, OrderType::GTC, pickSide(), price, 1), rejectionFor(book_, price));
        expectOrderRejected(book_.addOrder(1, OrderType::GTC, pickSide(), config_.book.minPrice, 0), RejectReason::zeroQuantity);
        expectOrderRejected(book_.addMarketOrder(1, pickSide(), 0), RejectReason::zeroQuantity);

        if (!reference_.orders().empty()) {
            OrderID id = reference_.orders().front().id;
            expectOrderRejected(book_.modifyOrder(id, price, 1), rejectionFor(book_, price), id);
            expectOrderRejected(book_.modifyOrder(id, config_.book.minPrice, 0), RejectReason::zeroQuantity, id);
        }
        ++counts_.rejected;
    }

    void changePolicy() {
        OwnerID owner = pickOwner();
        SelfTradePolicy policy = chance(50) ? SelfTradePolicy::cancelOldest : SelfTradePolicy::cancelNewest;

        reference_.setPolicy(owner, policy);
        book_.setSelfTradePolicy(owner, policy);
    }

    void moveBook() {
        OrderBook moved(std::move(book_));
        book_ = OrderBook(config_.book);
        book_ = std::move(moved);
    }

    void step() {
        if (config_.driftTicks != 0) moveMiddle();

        // A large book gets fewer market orders, cancels and modifies
        int roll = (config_.large && chance(75)) ? 0 : pick(0, 999);
        if (roll < 550) addOrder();
        else if (roll < 650) addMarketOrder();
        else if (roll < 820) cancelOrder();
        else if (roll < 980) modifyOrder();
        else if (roll < 988) sendSomethingIllegal();
        else if (roll < 998) changePolicy();
        else moveBook();
    }

    void followFeed() {
        if (!copy_) return;

        std::span<const BookEvent> events = book_.events();
        for (; applied_ < events.size(); ++applied_) {
            copy_->apply(events[applied_]);
            ++counts_.announced;
        }
    }

    // Some messages wait in the buffer, so that a move has them to carry
    void clearFeed() {
        book_.clearEvents();
        applied_ = 0;
    }

    void checkState() {
        ASSERT_EQ(book_.size(), reference_.orders().size());
        ASSERT_EQ(book_.empty(), reference_.orders().empty());

        for (Side side : {Side::buy, Side::sell}) {
            const Order* actual = bestOf(book_, side);
            const ReferenceOrder* expected = reference_.best(side);
            ASSERT_EQ(actual == nullptr, expected == nullptr);
            if (expected != nullptr) {
                ASSERT_EQ(actual->getID(), expected->id);
                ASSERT_EQ(actual->getOwnerID(), expected->owner);
                ASSERT_EQ(actual->getRemainingQuantity(), expected->quantity);
            }

            Levels levels = reference_.levels(side);
            ASSERT_EQ(levelsOf(book_, side), levels);

            Levels few(levels.begin(), levels.begin() + std::min<std::ptrdiff_t>(3, std::ssize(levels)));
            ASSERT_EQ(levelsOf(book_, side, 3), few);

            for (const auto& [price, quantity, count] : few) {
                ASSERT_EQ(book_.getLevelQuantity(side, price), quantity);
                ASSERT_EQ(book_.getLevelCount(side, price), count);
                ASSERT_EQ(book_.getLevelCount(otherSide(side), price), 0u);
            }
        }

        if (book_.empty()) ++counts_.emptyBooks;
        counts_.mostOrders = std::max(counts_.mostOrders, book_.size());
    }

    void checkEveryOrder() {
        for (const ReferenceOrder& expected : reference_.orders()) {
            const Order* actual = book_.getOrder(expected.id);
            ASSERT_NE(actual, nullptr);
            ASSERT_EQ(actual->getOwnerID(), expected.owner);
            ASSERT_EQ(actual->getSide(), expected.side);
            ASSERT_EQ(actual->getPrice(), expected.price);
            ASSERT_EQ(actual->getRemainingQuantity(), expected.quantity);
        }
    }

public:
    explicit RandomRun(const RunConfig& config)
        : config_ {config}, book_(config.book), generator_(config.seed),
          middle_ {config.book.minPrice / config.book.tickSize + (config.book.maxPrice / config.book.tickSize - config.book.minPrice / config.book.tickSize) / 2}
    {
        counts_.lowestMiddle = middle_;
        counts_.highestMiddle = middle_;
        if (config_.book.feed) copy_.emplace(book_.getSnapshot());
    }

    void run() {
        constexpr std::size_t STEPS = 20'000;

        for (std::size_t i {0}; i < STEPS; ++i) {
            SCOPED_TRACE(i);
            step();
            followFeed();
            // The reference goes through all its orders, so a large one is checked less often
            if (!config_.large || i % 50 == 0) checkState();
            if (i % (config_.large ? 1'000 : 100) == 0) {
                checkEveryOrder();
                if (copy_) ASSERT_EQ(copy_->snapshot(), book_.getSnapshot());
                clearFeed();
            }
            if (::testing::Test::HasFatalFailure()) return;
        }

#ifdef ORDERBOOK_BENCH_COUNTERS
        counts_.tableMoves = detail::benchCounters.tableMoves - countersBefore_.tableMoves;
        counts_.overflowHits = detail::benchCounters.overflowHits - countersBefore_.overflowHits;
#endif
    }

    const RunCounts& counts() const {
        return counts_;
    }
};

TEST(RandomTest, DefaultBandWithAClusterAndFarOutliers_MatchesTheReference) {
    RandomRun run({BookConfig {1, 1, 100'000}, 15, 400, 0, 12345});

    run.run();

    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().killedOrders, 50u);
    EXPECT_GT(run.counts().movedOrders, 100u);
    EXPECT_GT(run.counts().rejected, 100u);
    EXPECT_EQ(run.counts().cancelledNewest + run.counts().cancelledOldest, 0u);
}

TEST(RandomTest, SmallBandWithATickOfFive_MatchesTheReference) {
    RandomRun run({BookConfig {5, 5, 500}, 4, 10, 0, 777});

    run.run();

    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().emptyBooks, 10u);
    EXPECT_GT(run.counts().movedOrders, 100u);
}

TEST(RandomTest, BandOfAMillionPrices_MatchesTheReference) {
    RandomRun run({BookConfig {1, 1, 1'000'000}, 10, 100'000, 0, 2024});

    run.run();

    EXPECT_GT(run.counts().trades, 500u);
    EXPECT_GT(run.counts().killedOrders, 20u);
}

TEST(RandomTest, FewOwnersThatSelfTrade_MatchesTheReference) {
    RandomRun run({BookConfig {1, 1, 100'000}, 15, 400, OWNERS, 99});

    run.run();

    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().killedOrders, 50u);
    EXPECT_GT(run.counts().cancelledNewest, 200u);
    EXPECT_GT(run.counts().cancelledOldest, 200u);
}

// Past the 4096 orders of a chunk of the pool, and several orders at each price
TEST(RandomTest, LargeBook_MatchesTheReference) {
    RandomRun run({BookConfig {1, 1, 2'000}, 15, 20, 0, 4096, true});

    run.run();

    EXPECT_GT(run.counts().mostOrders, 5'000u);
    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().movedOrders, 100u);
    EXPECT_GT(run.counts().killedOrders, 5u);
}

TEST(RandomTest, LargeBookWithSelfTrades_MatchesTheReference) {
    RandomRun run({BookConfig {1, 1, 2'000}, 15, 20, OWNERS, 8192, true});

    run.run();

    EXPECT_GT(run.counts().mostOrders, 5'000u);
    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().cancelledNewest, 10u);
    EXPECT_GT(run.counts().cancelledOldest, 10u);
}

// The window has to move many times: the middle travels far, with a small window

TEST(RandomTest, WindowOf64WithADrift_MatchesTheReference) {
    RandomRun run({BookConfig {1, 1, 10'000'000, SelfTradePolicy::cancelNewest, 64}, 15, 400, 0, 31337, false, 100});

    run.run();

    EXPECT_GE(run.counts().highestMiddle - run.counts().lowestMiddle, 50 * 64);
    EXPECT_GE(run.counts().travelled, 1'000 * 64);
    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().killedOrders, 50u);
    EXPECT_GT(run.counts().movedOrders, 100u);
}

TEST(RandomTest, WindowOf1024WithADrift_MatchesTheReference) {
    RandomRun run({BookConfig {1, 1, 10'000'000, SelfTradePolicy::cancelNewest, 1'024}, 15, 400, 0, 4242, false, 1'000});

    run.run();

    EXPECT_GE(run.counts().highestMiddle - run.counts().lowestMiddle, 50 * 1'024);
    EXPECT_GE(run.counts().travelled, 1'000 * 1'024);
    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().movedOrders, 100u);
}

TEST(RandomTest, WindowOf64WithADriftAndSelfTrades_MatchesTheReference) {
    RandomRun run({BookConfig {1, 1, 10'000'000, SelfTradePolicy::cancelNewest, 64}, 15, 400, OWNERS, 5150, false, 100});

    run.run();

    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().cancelledNewest, 200u);
    EXPECT_GT(run.counts().cancelledOldest, 200u);
}

TEST(RandomTest, LargeBookWithAWindowOf64AndADrift_MatchesTheReference) {
    RandomRun run({BookConfig {1, 1, 10'000'000, SelfTradePolicy::cancelNewest, 64}, 15, 20, 0, 6060, true, 100});

    run.run();

    EXPECT_GT(run.counts().mostOrders, 5'000u);
    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().movedOrders, 100u);
}

TEST(RandomTest, WindowOf64WithATickOfFive_MatchesTheReference) {
    RandomRun run({BookConfig {5, 5, 50'000'000, SelfTradePolicy::cancelNewest, 64}, 15, 400, 0, 7070, false, 100});

    run.run();

    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().movedOrders, 100u);
}

TEST(RandomTest, WindowOfOneWithADrift_MatchesTheReference) {
    RandomRun run({BookConfig {1, 1, 10'000'000, SelfTradePolicy::cancelNewest, 1}, 15, 400, 0, 1111, false, 10});

    run.run();

    EXPECT_GE(run.counts().highestMiddle - run.counts().lowestMiddle, 50);
    EXPECT_GE(run.counts().travelled, 1'000);
    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().movedOrders, 100u);
}

TEST(RandomTest, DefaultBandWithAWindowOf64AndADrift_MatchesTheReference) {
    RandomRun run({BookConfig {.windowSize = 64}, 15, 400, 0, 2718, false, 100});

    run.run();

    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().movedOrders, 100u);
    EXPECT_GT(run.counts().rejected, 100u);
}

TEST(RandomTest, QuantitiesAbove2Pow32_MatchTheReference) {
    RandomRun run({BookConfig {1, 1, 100'000}, 15, 400, 0, 13579, false, 0, 1'000'000'000});

    run.run();

    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().killedOrders, 50u);
    EXPECT_GT(run.counts().movedOrders, 100u);
}

// --------------------------
// Feed on
// --------------------------
TEST(RandomTest, FeedOnWithAClusterAndFarOutliers_CopyMatchesTheBook) {
    RandomRun run({BookConfig {1, 1, 100'000, SelfTradePolicy::cancelNewest, 65'536, true}, 15, 400, 0, 2468});

    run.run();

    EXPECT_GT(run.counts().announced, 5'000u);
    EXPECT_GT(run.counts().trades, 1'000u);
    EXPECT_GT(run.counts().movedOrders, 100u);
}

TEST(RandomTest, FeedOnWithFewOwnersThatSelfTrade_CopyMatchesTheBook) {
    RandomRun run({BookConfig {1, 1, 100'000, SelfTradePolicy::cancelNewest, 65'536, true}, 15, 400, OWNERS, 1357});

    run.run();

    EXPECT_GT(run.counts().announced, 5'000u);
    EXPECT_GT(run.counts().cancelledNewest, 200u);
    EXPECT_GT(run.counts().cancelledOldest, 200u);
}

TEST(RandomTest, FeedOnWithAWindowOf64AndADrift_CopyMatchesTheBook) {
    RandomRun run({BookConfig {1, 1, 10'000'000, SelfTradePolicy::cancelNewest, 64, true}, 15, 400, 0, 8642, false, 100});

    run.run();

    EXPECT_GT(run.counts().announced, 5'000u);
    EXPECT_GE(run.counts().travelled, 1'000 * 64);
    EXPECT_GT(run.counts().movedOrders, 100u);
}

TEST(RandomTest, FeedOnWithAWindowOf64AndSelfTrades_CopyMatchesTheBook) {
    RandomRun run({BookConfig {1, 1, 10'000'000, SelfTradePolicy::cancelNewest, 64, true}, 15, 400, OWNERS, 9753, false, 100});

    run.run();

    EXPECT_GT(run.counts().announced, 5'000u);
    EXPECT_GT(run.counts().cancelledNewest, 200u);
    EXPECT_GT(run.counts().cancelledOldest, 200u);
}

#if defined(ORDERBOOK_BENCH_COUNTERS) && ORDERBOOK_TABLE_PAGE_SIZE == 64
// --------------------------
// With small pages in the order table
// --------------------------
// Only in the binary built with pages of 64 IDs that move at 8 orders
TEST(RandomSmallTableTest, ClusterAndFarOutliers_PagesMoveAndOrdersAreFoundInTheOverflow) {
    RandomRun run({BookConfig {1, 1, 100'000}, 15, 400, 0, 12345});

    run.run();

    EXPECT_GT(run.counts().tableMoves, 100u);
    EXPECT_GT(run.counts().overflowHits, 300u);
}

TEST(RandomSmallTableTest, WindowOf64WithADrift_PagesMoveAndOrdersAreFoundInTheOverflow) {
    RandomRun run({BookConfig {1, 1, 10'000'000, SelfTradePolicy::cancelNewest, 64}, 15, 400, 0, 31337, false, 100});

    run.run();

    EXPECT_GT(run.counts().tableMoves, 100u);
    EXPECT_GT(run.counts().overflowHits, 300u);
}
#endif
