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
    Trades  trades;
    OrderStatus status {OrderStatus::ok};
    std::vector<OrderID> cancelledOrders = {};
};

void printTrade(const Trade& trade);
void printTrades(const Trades& trades);

} // namespace orderbook
