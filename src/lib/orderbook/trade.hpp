#pragma once
#include "orderbook/types.hpp"

#include <vector>

namespace orderbook {

struct Trade {
    OrderID bidID;
    OrderID askID;
    Price price;
    Quantity quantity;
    OwnerID bidOwner;
    OwnerID askOwner;
};

using Trades = std::vector<Trade>;

struct OrderResult {
    OrderID orderID;
    Quantity filledQuantity {0};
    Quantity restingQuantity {0};
    OrderID replacedOrderID {0};
    Trades trades {};
    std::vector<OrderID> selfTradeCancelledIDs {};
    OrderState state {OrderState::newOrder};
    CancelReason cancelReason {CancelReason::none};
    RejectReason rejectReason {RejectReason::none};
};

// A cancel never trades, so it has no lists to return
struct CancelResult {
    OrderID orderID;
    Quantity filledQuantity {0};
    OrderState state {OrderState::cancelled};
    CancelReason cancelReason {CancelReason::none};
    RejectReason rejectReason {RejectReason::none};
};

void printTrade(const Trade& trade);
void printTrades(const Trades& trades);

} // namespace orderbook
