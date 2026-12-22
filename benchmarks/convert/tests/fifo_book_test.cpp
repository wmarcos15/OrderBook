#include "fifo_book.hpp"

#include "orderbook/orderbook.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <random>
#include <unordered_map>
#include <vector>

using convert::BookState;
using convert::Fill;
using convert::FifoBook;
using convert::OrderInfo;

namespace {

constexpr std::int32_t BID_LOW = 900;
constexpr std::int32_t BID_HIGH = 1'000;
constexpr std::int32_t ASK_LOW = 1'001;
constexpr std::int32_t ASK_HIGH = 1'100;

// The orders a test has made, with a way to pick one at random and to forget one
class LiveSet {
    private:
        std::vector<std::uint64_t> ids_;
        std::unordered_map<std::uint64_t, std::size_t> position_;

    public:
        bool empty() const {return ids_.empty();}
        std::uint64_t at(std::size_t i) const {return ids_[i];}
        std::size_t size() const {return ids_.size();}

        void insert(std::uint64_t id) {
            position_[id] = ids_.size();
            ids_.push_back(id);
        }

        void erase(std::uint64_t id) {
            std::size_t i = position_.at(id);
            ids_[i] = ids_.back();
            position_[ids_[i]] = i;
            ids_.pop_back();
            position_.erase(id);
        }
};

}

TEST(FifoBook, Add_FirstOrders_GetIDsFromOne) {
    FifoBook book;

    EXPECT_EQ(book.add(false, 100, 10), 1u);
    EXPECT_EQ(book.add(true, 105, 10), 2u);
    EXPECT_EQ(book.nextID(), 3u);
}

TEST(FifoBook, Add_SameLevel_JoinsTheTail) {
    FifoBook book;
    std::uint64_t first = book.add(false, 100, 10);
    std::uint64_t second = book.add(false, 100, 20);

    EXPECT_TRUE(book.isHeadOfBest(first));
    EXPECT_FALSE(book.isHeadOfBest(second));
    EXPECT_FALSE(book.isTail(first));
    EXPECT_TRUE(book.isTail(second));
    EXPECT_EQ(book.ordersAt(false, 100), 2u);
}

TEST(FifoBook, IsHeadOfBest_HeadOfAWorseLevel_IsFalse) {
    FifoBook book;
    book.add(false, 100, 10);
    std::uint64_t worse = book.add(false, 99, 10);

    EXPECT_FALSE(book.isHeadOfBest(worse));
}

TEST(FifoBook, Remove_OnlyOrderOfALevel_RemovesTheLevel) {
    FifoBook book;
    std::uint64_t only = book.add(true, 105, 10);
    book.add(true, 106, 10);

    book.remove(only);

    EXPECT_EQ(book.bestPrice(true), 106);
    EXPECT_EQ(book.ordersAt(true, 105), 0u);
    EXPECT_FALSE(book.contains(only));
}

TEST(FifoBook, Remove_MissingOrder_Throws) {
    FifoBook book;

    EXPECT_THROW(book.remove(7), std::invalid_argument);
}

TEST(FifoBook, Reduce_KeepsPlaceAndShrinksTheLevel) {
    FifoBook book;
    std::uint64_t first = book.add(false, 100, 50);
    book.add(false, 100, 20);

    book.reduce(first, 30);

    EXPECT_TRUE(book.isHeadOfBest(first));
    EXPECT_EQ(book.state().bidQty, 50u);
}

TEST(FifoBook, Reduce_ToZeroOrAbove_Throws) {
    FifoBook book;
    std::uint64_t id = book.add(false, 100, 50);

    EXPECT_THROW(book.reduce(id, 0), std::invalid_argument);
    EXPECT_THROW(book.reduce(id, 51), std::invalid_argument);
}

TEST(FifoBook, Modify_SameEverything_KeepsTheIDAndNothingIsConsumed) {
    FifoBook book;
    std::uint64_t id = book.add(false, 100, 50);

    EXPECT_EQ(book.modify(id, 100, 50), id);
    EXPECT_EQ(book.nextID(), 2u);
}

TEST(FifoBook, Modify_SamePriceLess_KeepsIDAndPlace) {
    FifoBook book;
    std::uint64_t first = book.add(false, 100, 50);
    book.add(false, 100, 20);

    EXPECT_EQ(book.modify(first, 100, 10), first);
    EXPECT_TRUE(book.isHeadOfBest(first));
}

TEST(FifoBook, Modify_SamePriceMore_GetsANewIDAtTheTail) {
    FifoBook book;
    std::uint64_t first = book.add(false, 100, 50);
    book.add(false, 100, 20);

    std::uint64_t moved = book.modify(first, 100, 60);

    EXPECT_EQ(moved, 3u);
    EXPECT_FALSE(book.contains(first));
    EXPECT_TRUE(book.isTail(moved));
}

TEST(FifoBook, Modify_NewPrice_GetsANewIDAtTheTailOfTheOtherLevel) {
    FifoBook book;
    std::uint64_t first = book.add(false, 100, 50);
    book.add(false, 99, 20);

    std::uint64_t moved = book.modify(first, 99, 50);

    EXPECT_EQ(book.ordersAt(false, 100), 0u);
    EXPECT_EQ(book.ordersAt(false, 99), 2u);
    EXPECT_TRUE(book.isTail(moved));
}

TEST(FifoBook, Crosses_BuyAtOrAboveTheBestAsk_IsTrue) {
    FifoBook book;
    book.add(true, 105, 10);

    EXPECT_TRUE(book.crosses(false, 105));
    EXPECT_TRUE(book.crosses(false, 106));
    EXPECT_FALSE(book.crosses(false, 104));
}

TEST(FifoBook, Crosses_SellAtOrBelowTheBestBid_IsTrue) {
    FifoBook book;
    book.add(false, 100, 10);

    EXPECT_TRUE(book.crosses(true, 100));
    EXPECT_TRUE(book.crosses(true, 99));
    EXPECT_FALSE(book.crosses(true, 101));
}

TEST(FifoBook, Crosses_EmptyOppositeSide_IsFalse) {
    FifoBook book;
    book.add(false, 100, 10);

    EXPECT_FALSE(book.crosses(false, 1'000'000));
}

TEST(FifoBook, BestWithout_LevelThatEmpties_IsTheNextLevel) {
    FifoBook book;
    book.add(false, 100, 10);
    book.add(false, 98, 10);
    book.add(true, 105, 10);

    EXPECT_EQ(book.bestWithout(false, 100), 98);
    EXPECT_EQ(book.bestWithout(false, 98), 100);
    EXPECT_EQ(book.bestWithout(true, 105), 0);
}

TEST(FifoBook, State_TwoSides_ReportsBestQuantitiesAndSizes) {
    FifoBook book;
    book.add(false, 100, 10);
    book.add(false, 100, 15);
    book.add(false, 98, 7);
    book.add(true, 105, 4);

    BookState state = book.state();

    EXPECT_EQ(state.bestBid, 100);
    EXPECT_EQ(state.bestAsk, 105);
    EXPECT_EQ(state.bidQty, 25u);
    EXPECT_EQ(state.askQty, 4u);
    EXPECT_EQ(state.restingBid, 3u);
    EXPECT_EQ(state.restingAsk, 1u);
    EXPECT_EQ(state.resting(), 4u);
    EXPECT_EQ(state.levelsBid, 2u);
    EXPECT_EQ(state.levelsAsk, 1u);
}

TEST(FifoBook, State_EmptyBook_IsAllZero) {
    FifoBook book;

    BookState state = book.state();

    EXPECT_EQ(state.bestBid, 0);
    EXPECT_EQ(state.bestAsk, 0);
    EXPECT_EQ(state.resting(), 0u);
}

TEST(FifoBook, SimulateIoc_SellerAcrossTwoLevels_TakesBestFirstInQueueOrder) {
    FifoBook book;
    std::uint64_t a = book.add(false, 100, 10);
    std::uint64_t b = book.add(false, 100, 20);
    std::uint64_t c = book.add(false, 99, 30);

    std::vector<Fill> fills;
    std::uint32_t filled = book.simulateIoc(true, 99, 45, fills);

    EXPECT_EQ(filled, 45u);
    ASSERT_EQ(fills.size(), 3u);
    EXPECT_EQ(fills[0], (Fill {a, 10}));
    EXPECT_EQ(fills[1], (Fill {b, 20}));
    EXPECT_EQ(fills[2], (Fill {c, 15}));
}

TEST(FifoBook, SimulateIoc_LimitStopsTheWalk_FillsLess) {
    FifoBook book;
    book.add(true, 105, 10);
    book.add(true, 106, 10);

    std::vector<Fill> fills;

    EXPECT_EQ(book.simulateIoc(false, 105, 15, fills), 10u);
    EXPECT_EQ(fills.size(), 1u);
}

TEST(FifoBook, SimulateIoc_DoesNotChangeTheBook) {
    FifoBook book;
    book.add(true, 105, 10);

    std::vector<Fill> fills;
    book.simulateIoc(false, 105, 10, fills);

    EXPECT_EQ(book.size(), 1u);
    EXPECT_EQ(book.nextID(), 2u);
}

// Test 3: the IDs and the fills of 100,000 random operations are the engine's
TEST(FifoBook, RandomOperations_AgainstTheEngine_GiveIdenticalIDsFillsAndState) {
    orderbook::BookConfig config;
    config.tickSize = 1;
    config.minPrice = 1;
    config.maxPrice = 2'000;
    orderbook::OrderBook engine(config);

    FifoBook model;
    LiveSet live;
    std::mt19937_64 rng(2025);
    orderbook::OwnerID nextOwner {1};
    std::vector<Fill> fills;

    auto pick = [&](std::int32_t low, std::int32_t high) {
        return low + static_cast<std::int32_t>(rng() % static_cast<std::uint64_t>(high - low + 1));
    };
    auto quantity = [&]() {return static_cast<std::uint32_t>(1 + rng() % 300);};

    for (int step {0}; step < 100'000; ++step) {
        std::uint64_t dice = rng() % 100;

        if (dice < 40 || live.empty()) {
            bool sell = rng() % 2;
            std::int32_t price = sell ? pick(ASK_LOW, ASK_HIGH) : pick(BID_LOW, BID_HIGH);
            std::uint32_t qty = quantity();

            std::uint64_t id = model.add(sell, price, qty);
            orderbook::OrderResult result = engine.addOrder(nextOwner++, orderbook::OrderType::GTC,
                    sell ? orderbook::Side::sell : orderbook::Side::buy, price, qty);

            ASSERT_EQ(result.orderID, id) << "step " << step;
            ASSERT_TRUE(result.trades.empty());
            live.insert(id);
        } else if (dice < 55) {
            bool sell = rng() % 2;
            std::int32_t limit = pick(BID_LOW + 50, ASK_HIGH - 50);
            std::uint32_t qty = quantity();

            std::uint32_t expectedFilled = model.simulateIoc(sell, limit, qty, fills);
            orderbook::OrderResult result = engine.addOrder(nextOwner++, orderbook::OrderType::IOC,
                    sell ? orderbook::Side::sell : orderbook::Side::buy, limit, qty);

            ASSERT_EQ(result.orderID, model.consumeID()) << "step " << step;
            ASSERT_EQ(result.trades.size(), fills.size()) << "step " << step;
            std::uint32_t filled {0};
            for (std::size_t i {0}; i < fills.size(); ++i) {
                const orderbook::Trade& trade = result.trades[i];
                ASSERT_EQ(sell ? trade.bidID : trade.askID, fills[i].id) << "step " << step;
                ASSERT_EQ(trade.quantity, fills[i].qty) << "step " << step;
                filled += trade.quantity;

                OrderInfo info;
                ASSERT_TRUE(model.find(fills[i].id, info));
                if (fills[i].qty == info.qty) {
                    model.remove(fills[i].id);
                    live.erase(fills[i].id);
                } else {
                    model.reduce(fills[i].id, info.qty - fills[i].qty);
                }
            }
            ASSERT_EQ(filled, expectedFilled);
        } else if (dice < 75) {
            std::uint64_t id = live.at(rng() % live.size());

            engine.cancelOrder(id);
            model.remove(id);
            live.erase(id);
        } else {
            std::uint64_t id = live.at(rng() % live.size());
            OrderInfo info;
            ASSERT_TRUE(model.find(id, info));

            // The same price with the same, less or more shares, or another price of the side
            std::int32_t price = info.price;
            std::uint32_t qty = info.qty;
            switch (rng() % 4) {
            case 0: break;
            case 1: qty = 1 + static_cast<std::uint32_t>(rng() % info.qty); break;
            case 2: qty = info.qty + quantity(); break;
            default:
                price = info.sell ? pick(ASK_LOW, ASK_HIGH) : pick(BID_LOW, BID_HIGH);
                qty = quantity();
            }

            std::optional<orderbook::OrderResult> result = engine.modifyOrder(id, price, qty);
            std::uint64_t expected = model.modify(id, price, qty);

            ASSERT_TRUE(result.has_value());
            ASSERT_EQ(result->orderID, expected) << "step " << step;
            ASSERT_TRUE(result->trades.empty());
            if (expected != id) {
                live.erase(id);
                live.insert(expected);
            }
        }

        if (step % 997 == 0) {
            BookState state = model.state();
            const orderbook::Order* bid = engine.getBestBid();
            const orderbook::Order* ask = engine.getBestAsk();

            ASSERT_EQ(state.bestBid, bid ? bid->getPrice() : 0) << "step " << step;
            ASSERT_EQ(state.bestAsk, ask ? ask->getPrice() : 0) << "step " << step;
            ASSERT_EQ(state.bidQty, bid ? engine.getLevelQuantity(orderbook::Side::buy, bid->getPrice()) : 0u);
            ASSERT_EQ(state.askQty, ask ? engine.getLevelQuantity(orderbook::Side::sell, ask->getPrice()) : 0u);
            ASSERT_EQ(state.resting(), engine.size());
        }
    }
}
