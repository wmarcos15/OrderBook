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

    struct Found {
        std::vector<Added>* queue;
        std::vector<Added>::iterator it;
    };

    Found find(OrderID id) {
        for (Orders* side : {&bids_, &asks_}) {
            for (auto& [price, queue] : *side) {
                for (auto it = queue.begin(); it != queue.end(); ++it) {
                    if (it->orderID == id) return {&queue, it};
                }
            }
        }
        ADD_FAILURE() << "order " << id << " is not in the copy";
        return {nullptr, {}};
    }

    void take(const Found& found, Quantity quantity) {
        if (found.it->quantity > quantity) found.it->quantity -= quantity;
        else found.queue->erase(found.it);
    }

    void change(const Added& added) {
        // A snapshot does not say what an order replaced
        Added order = added;
        order.replacedOrderID = 0;
        Orders& side = (order.side == Side::buy) ? bids_ : asks_;
        side[order.price].push_back(order);
    }

    void change(const Executed& executed) {
        Found found = find(executed.restingID);
        if (found.queue == nullptr) return;

        EXPECT_EQ(executed.price, found.it->price);
        EXPECT_LE(executed.quantity, found.it->quantity);
        take(found, executed.quantity);
    }

    void change(const Reduced& reduced) {
        Found found = find(reduced.orderID);
        if (found.queue == nullptr) return;

        EXPECT_LT(reduced.removedQuantity, found.it->quantity);
        take(found, reduced.removedQuantity);
    }

    void change(const Cancelled& cancelled) {
        Found found = find(cancelled.orderID);
        if (found.queue == nullptr) return;

        EXPECT_EQ(cancelled.removedQuantity, found.it->quantity);
        take(found, cancelled.removedQuantity);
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
