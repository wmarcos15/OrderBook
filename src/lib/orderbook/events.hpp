#pragma once
#include "orderbook/types.hpp"

#include <cstdint>
#include <variant>
#include <vector>

namespace orderbook {

struct Added {
    OrderID orderID;
    Quantity quantity;
    OrderID replacedOrderID;
    Price price;
    OwnerID owner;
    Side side;

    bool operator==(const Added&) const = default;
};

struct Executed {
    OrderID restingID;
    OrderID incomingID;
    Quantity quantity;
    Price price;
    OwnerID restingOwner;
    OwnerID incomingOwner;

    bool operator==(const Executed&) const = default;
};

struct Reduced {
    OrderID orderID;
    Quantity removedQuantity;

    bool operator==(const Reduced&) const = default;
};

struct Cancelled {
    OrderID orderID;
    Quantity removedQuantity;
    CancelReason reason;

    bool operator==(const Cancelled&) const = default;
};

using Change = std::variant<Added, Executed, Reduced, Cancelled>;

struct BookEvent {
    std::uint64_t sequence;
    Change change;

    bool operator==(const BookEvent&) const = default;
};

struct BookSnapshot {
    std::uint64_t sequence;
    std::vector<Added> bids;
    std::vector<Added> asks;

    bool operator==(const BookSnapshot&) const = default;
};

} // namespace orderbook
