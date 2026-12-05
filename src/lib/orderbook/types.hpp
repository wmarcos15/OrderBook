#pragma once
#include <cstdint>

namespace orderbook {

using Price = std::int32_t;
using Quantity = std::uint64_t;
using OrderID = std::uint64_t;

using OwnerID = std::uint32_t;

enum class Side {
    buy,
    sell
};

enum class OrderType {
    GTC,
    FOK,
    IOC
};

enum class SelfTradePolicy {
    cancelOldest,
    cancelNewest
};

enum class OrderState {
    newOrder,
    partiallyFilled,
    filled,
    cancelled,
    rejected
};

enum class CancelReason {
    none,
    unfilled,
    fillOrKill,
    selfTrade,
    requested,
    expired,
    replaced
};

enum class RejectReason {
    none,
    priceBelowMinimum,
    priceAboveMaximum,
    priceOffTick,
    zeroQuantity,
    unknownOrder
};

} // namespace orderbook
