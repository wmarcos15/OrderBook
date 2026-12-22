#pragma once
#include "orderbook/types.hpp"

#include <algorithm>
#include <cassert>

namespace orderbook {

class Order {
    private:
        OrderID id_;
        Quantity startQuantity_;
        Quantity remainingQuantity_;
        Price price_;
        OwnerID ownerID_;
        OrderType type_;
        Side side_;

    public:
        Order(OrderID id, OwnerID owner, OrderType type, Side side, Price price, Quantity quantity)
            : id_ {id}, startQuantity_ {quantity}, remainingQuantity_ {quantity}, price_ {price}, ownerID_ {owner}, type_ {type}, side_ {side} {}

        OrderID getID() const {return id_;}
        OrderType getType() const {return type_;}
        Side getSide() const {return side_;}
        Price getPrice() const {return price_;}
        Quantity getStartQuantity() const {return startQuantity_;}
        Quantity getRemainingQuantity() const {return remainingQuantity_;}
        OwnerID getOwnerID() const {return ownerID_;}
        bool isFilled() const {return remainingQuantity_ == 0;}
        void fill(Quantity qty) {remainingQuantity_ -= std::min(remainingQuantity_, qty);}

        void reduce(Quantity qty) {
            assert(qty <= remainingQuantity_);
            startQuantity_ -= qty;
            remainingQuantity_ -= qty;
        }
};

} // namespace orderbook
