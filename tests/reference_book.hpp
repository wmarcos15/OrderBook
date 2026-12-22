#pragma once
#include "orderbook/trade.hpp"
#include "orderbook/types.hpp"
#include "test_utils.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

namespace orderbook::test {

struct ReferenceOrder {
    OrderID id;
    OwnerID owner;
    Side side;
    Price price;
    Quantity quantity;
    Quantity traded {0};
};

// The rules of the book written the plain way, to compare the engine with: a
// list of orders by arrival, searched from the start every time.
class ReferenceBook {
private:
    std::vector<ReferenceOrder> orders_;
    std::unordered_map<OwnerID, SelfTradePolicy> policies_;
    OrderID nextID_ {1};

    static bool isBetter(Side side, Price a, Price b) {
        return (side == Side::buy) ? a > b : a < b;
    }

    std::vector<ReferenceOrder>::iterator locate(OrderID id) {
        return std::find_if(orders_.begin(), orders_.end(),
                            [&](const ReferenceOrder& order) { return order.id == id; });
    }

    static OrderResult unknownOrder(OrderID id) {
        return {.orderID = id, .state = OrderState::rejected, .rejectReason = RejectReason::unknownOrder};
    }

    static void describe(OrderResult& result, const ReferenceOrder& order, bool rests) {
        result.filledQuantity = order.traded;
        result.restingQuantity = rests ? order.quantity : 0;

        if (result.cancelReason != CancelReason::none) result.state = OrderState::cancelled;
        else if (order.quantity == 0) result.state = OrderState::filled;
        else if (order.traded > 0) result.state = OrderState::partiallyFilled;
        else result.state = OrderState::newOrder;
    }

    // Trades what it can and returns the order with what is left
    ReferenceOrder match(ReferenceOrder incoming, OrderResult& result) {
        Side opposite = otherSide(incoming.side);

        while (incoming.quantity > 0) {
            const ReferenceOrder* resting = best(opposite);
            if (resting == nullptr || isBetter(incoming.side, resting->price, incoming.price)) break;

            auto it = locate(resting->id);
            if (it->owner == incoming.owner) {
                if (getPolicy(incoming.owner) == SelfTradePolicy::cancelNewest) {
                    result.cancelReason = CancelReason::selfTrade;
                    break;
                }
                result.selfTradeCancelledIDs.push_back(it->id);
                orders_.erase(it);
                continue;
            }

            Quantity quantity = std::min(incoming.quantity, it->quantity);
            const ReferenceOrder& bid = (incoming.side == Side::buy) ? incoming : *it;
            const ReferenceOrder& ask = (incoming.side == Side::buy) ? *it : incoming;
            result.trades.push_back({bid.id, ask.id, it->price, quantity, bid.owner, ask.owner});

            incoming.quantity -= quantity;
            incoming.traded += quantity;
            it->quantity -= quantity;
            it->traded += quantity;
            if (it->quantity == 0) orders_.erase(it);
        }

        return incoming;
    }

public:
    OrderResult add(OwnerID owner, OrderType type, Side side, Price price, Quantity quantity) {
        ReferenceOrder incoming {nextID_++, owner, side, price, quantity};
        OrderResult result {.orderID = incoming.id};

        if (type == OrderType::FOK) {
            ReferenceBook trial = *this;
            OrderResult trialResult {.orderID = incoming.id};
            if (trial.match(incoming, trialResult).quantity > 0) {
                result.cancelReason = (trialResult.cancelReason == CancelReason::selfTrade)
                    ? CancelReason::selfTrade : CancelReason::fillOrKill;
                describe(result, incoming, false);
                return result;
            }
        }

        incoming = match(incoming, result);
        bool stopped = result.cancelReason == CancelReason::selfTrade;
        bool rests = type == OrderType::GTC && incoming.quantity > 0 && !stopped;
        if (type == OrderType::IOC && incoming.quantity > 0 && !stopped)
            result.cancelReason = CancelReason::unfilled;

        describe(result, incoming, rests);
        if (rests) orders_.push_back(incoming);
        return result;
    }

    OrderResult addMarket(OwnerID owner, Side side, Quantity quantity) {
        Price worst = (side == Side::buy) ? std::numeric_limits<Price>::max() : 0;
        return add(owner, OrderType::IOC, side, worst, quantity);
    }

    CancelResult cancel(OrderID id, CancelReason reason = CancelReason::requested) {
        auto it = locate(id);
        if (it == orders_.end())
            return {.orderID = id, .state = OrderState::rejected, .rejectReason = RejectReason::unknownOrder};

        CancelResult result {.orderID = id, .filledQuantity = it->traded, .cancelReason = reason};
        orders_.erase(it);
        return result;
    }

    OrderResult modify(OrderID id, Price price, Quantity quantity) {
        auto it = locate(id);
        if (it == orders_.end()) return unknownOrder(id);

        if (price == it->price && quantity <= it->quantity) {
            it->quantity = quantity;

            OrderResult result {.orderID = id};
            describe(result, *it, true);
            return result;
        }

        ReferenceOrder old = *it;
        orders_.erase(it);

        OrderResult result = add(old.owner, OrderType::GTC, old.side, price, quantity);
        result.replacedOrderID = id;
        return result;
    }

    void setPolicy(OwnerID owner, SelfTradePolicy policy) {
        policies_[owner] = policy;
    }

    SelfTradePolicy getPolicy(OwnerID owner) const {
        auto it = policies_.find(owner);
        return (it == policies_.end()) ? SelfTradePolicy::cancelNewest : it->second;
    }

    // The oldest order at the best price
    const ReferenceOrder* best(Side side) const {
        const ReferenceOrder* found {nullptr};
        for (const ReferenceOrder& order : orders_) {
            if (order.side != side) continue;
            if (found == nullptr || isBetter(side, order.price, found->price)) found = &order;
        }
        return found;
    }

    const std::vector<ReferenceOrder>& orders() const {
        return orders_;
    }

    OrderID nextID() const {
        return nextID_;
    }

    Levels levels(Side side) const {
        std::map<Price, std::pair<Quantity, std::size_t>> totals;
        for (const ReferenceOrder& order : orders_) {
            if (order.side != side) continue;
            auto& [quantity, count] = totals[order.price];
            quantity += order.quantity;
            ++count;
        }

        Levels levels;
        for (const auto& [price, total] : totals)
            levels.push_back({price, total.first, total.second});
        if (side == Side::buy) std::reverse(levels.begin(), levels.end());
        return levels;
    }
};

} // namespace orderbook::test
