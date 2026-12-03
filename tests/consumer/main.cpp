#include "orderbook/orderbook.hpp"

// The library headers must only be reachable through the orderbook/ prefix
#if __has_include("orderbook.hpp") || __has_include("types.hpp") || __has_include("order.hpp") || __has_include("trade.hpp") || __has_include("events.hpp")
#error "a bare OrderBook header name resolves"
#endif

#include <iostream>

int main() {
    orderbook::OrderBook book;

    book.addOrder(1, orderbook::OrderType::GTC, orderbook::Side::sell, 100, 10);
    orderbook::OrderResult result = book.addOrder(2, orderbook::OrderType::GTC, orderbook::Side::buy, 100, 10);

    if (result.trades.size() != 1) {
        std::cerr << "ERROR: expected one trade, got " << result.trades.size() << "\n";
        return 1;
    }

    return 0;
}
