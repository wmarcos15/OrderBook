#pragma once
#include "orderbook/events.hpp"
#include "orderbook/types.hpp"

#include <gtest/gtest.h>
#include <cstdint>
#include <map>
#include <variant>
#include <vector>

namespace orderbook {

inline bool operator==(const BookSnapshot& left, const BookSnapshot& right) {
    return left.sequence == right.sequence && left.bids == right.bids && left.asks == right.asks;
}

} // namespace orderbook

namespace orderbook::test {

// What a consumer of the feed keeps: a snapshot plus every message after it
class BookCopy {
private:
    using Orders = std::map<Price, std::vector<Added>>;

    std::uint64_t sequence_;
    Orders bids_;
    Orders asks_;

    void reduce(OrderID id, Quantity removed) {
        for (Orders* side : {&bids_, &asks_}) {
            for (auto& [price, queue] : *side) {
                for (auto it = queue.begin(); it != queue.end(); ++it) {
                    if (it->orderID != id) continue;

                    if (it->quantity > removed) it->quantity -= removed;
                    else queue.erase(it);
                    return;
                }
            }
        }
        ADD_FAILURE() << "order " << id << " is not in the copy";
    }

    void change(const Added& added) {
        // A snapshot does not say what an order replaced
        Added order = added;
        order.replacedOrderID = 0;
        Orders& side = (order.side == Side::buy) ? bids_ : asks_;
        side[order.price].push_back(order);
    }

    void change(const Executed& executed) { reduce(executed.restingID, executed.quantity); }
    void change(const Reduced& reduced) { reduce(reduced.orderID, reduced.removedQuantity); }
    void change(const Cancelled& cancelled) { reduce(cancelled.orderID, cancelled.removedQuantity); }

public:
    explicit BookCopy(const BookSnapshot& snapshot) : sequence_(snapshot.sequence) {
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
