#pragma once
#include "orderbook/events.hpp"
#include "orderbook/types.hpp"

#include <gtest/gtest.h>
#include <cstdint>
#include <map>
#include <variant>
#include <vector>

namespace orderbook::test {

// What a consumer of the feed keeps: a snapshot plus every message after it
class BookCopy {
private:
    using Orders = std::map<Price, std::vector<Added>>;

    std::uint64_t sequence_;
    Orders bids_;
    Orders asks_;

    Added* find(OrderID id) {
        for (Orders* side : {&bids_, &asks_}) {
            for (auto& [price, queue] : *side) {
                for (Added& order : queue) {
                    if (order.orderID == id) return &order;
                }
            }
        }
        ADD_FAILURE() << "order " << id << " is not in the copy";
        return nullptr;
    }

    void take(Added& order, Quantity quantity) {
        if (order.quantity > quantity) {
            order.quantity -= quantity;
            return;
        }

        // order is in the queue that erase_if shifts, so the ID is copied first
        OrderID id = order.orderID;
        Orders& side = (order.side == Side::buy) ? bids_ : asks_;
        std::erase_if(side[order.price], [id](const Added& other) { return other.orderID == id; });
    }

    void change(const Added& added) {
        // A snapshot does not say what an order replaced
        Added order = added;
        order.replacedOrderID = 0;
        Orders& side = (order.side == Side::buy) ? bids_ : asks_;
        side[order.price].push_back(order);
    }

    void change(const Executed& executed) {
        Added* order = find(executed.restingID);
        if (order == nullptr) return;

        EXPECT_EQ(executed.price, order->price);
        EXPECT_LE(executed.quantity, order->quantity);
        take(*order, executed.quantity);
    }

    void change(const Reduced& reduced) {
        Added* order = find(reduced.orderID);
        if (order == nullptr) return;

        EXPECT_LT(reduced.removedQuantity, order->quantity);
        take(*order, reduced.removedQuantity);
    }

    void change(const Cancelled& cancelled) {
        Added* order = find(cancelled.orderID);
        if (order == nullptr) return;

        EXPECT_EQ(cancelled.removedQuantity, order->quantity);
        take(*order, cancelled.removedQuantity);
    }

public:
    explicit BookCopy(const BookSnapshot& snapshot)
        : sequence_ {snapshot.sequence}
    {
        for (const Added& order : snapshot.bids)
            bids_[order.price].push_back(order);
        for (const Added& order : snapshot.asks)
            asks_[order.price].push_back(order);
    }

    void apply(const BookEvent& event) {
        EXPECT_EQ(event.sequence, sequence_ + 1);
        sequence_ = event.sequence;
        std::visit([this](const auto& change) { this->change(change); }, event.change);
    }

    // As getSnapshot reports it
    BookSnapshot snapshot() const {
        BookSnapshot copy {sequence_, {}, {}};
        for (auto level = bids_.rbegin(); level != bids_.rend(); ++level)
            copy.bids.insert(copy.bids.end(), level->second.begin(), level->second.end());
        for (const auto& [price, queue] : asks_)
            copy.asks.insert(copy.asks.end(), queue.begin(), queue.end());
        return copy;
    }
};

} // namespace orderbook::test
