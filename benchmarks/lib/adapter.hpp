#pragma once
#include "bench_abi.h"
#if __has_include("orderbook/orderbook.hpp")
#include "orderbook/orderbook.hpp"
#else
#include "orderbook.hpp" // releases up to v2.3.1
#endif

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

// BENCH_API says which generation of the engine this library is built against:
// 1 = v1.0.0 (no owners, no band), 2 = v2.0.0 to v2.2.1, 3 = v2.3.0 to v3 (price window),
// 4 = main (rejects bad orders instead of throwing)
#ifndef BENCH_API
#error "BENCH_API must be 1, 2, 3 or 4"
#endif

#if defined(BENCH_FEED) && BENCH_API < 4
#error "BENCH_FEED needs BENCH_API 4: older tags have no feed"
#endif

namespace bench {

#if BENCH_API == 1
using EngineBook = ::OrderBook;
using EngineSide = ::Side;
using EngineType = ::OrderType;
#else
using EngineBook = orderbook::OrderBook;
using EngineSide = orderbook::Side;
using EngineType = orderbook::OrderType;
#endif

constexpr std::uint32_t DEFAULT_WINDOW = 65'536;
#if BENCH_API >= 3
constexpr std::uint32_t MAX_WINDOW     = 262'144; // 2^18: the largest window the engine questions use, about 10 MB a book
#else
constexpr std::uint32_t MAX_WINDOW     = 65'536;
#endif
constexpr std::uint64_t NO_LIMIT       = std::numeric_limits<std::uint64_t>::max();

// Only v2.2.x allocates one level per price of the band, so only there the band is limited
#if BENCH_API == 2 && __has_include("ladder.hpp")
constexpr std::uint64_t MAX_BAND_PRICES = 1'000'000;
#else
constexpr std::uint64_t MAX_BAND_PRICES = NO_LIMIT;
#endif

#if BENCH_API == 1
constexpr std::uint32_t CAPS = 0;
#elif BENCH_API == 2
constexpr std::uint32_t CAPS = BENCH_CAP_OWNERS | BENCH_CAP_DEPTH;
#else
constexpr std::uint32_t CAPS = BENCH_CAP_OWNERS | BENCH_CAP_DEPTH | BENCH_CAP_WINDOW;
#endif

constexpr bool HAS_DEPTH = (CAPS & BENCH_CAP_DEPTH) != 0;

struct AddResult {
    std::uint64_t id {0};
    std::uint64_t filled {0};
    std::uint32_t trades {0};
};

struct Level {
    std::int32_t price;
    std::uint64_t qty;
    std::size_t count;
};

// The band as every library sees it: minPrice up and maxPrice down to the tick, window defaulted
inline bench_book_config normalised(bench_book_config config) {
    if (config.tick <= 0) return config;

    std::int64_t tick = config.tick;
    std::int64_t low = (std::int64_t {config.min_price} + tick - 1) / tick * tick;
    std::int64_t high = std::int64_t {config.max_price} / tick * tick;
    if (config.min_price <= 0) low = config.min_price;

    config.min_price = static_cast<std::int32_t>(low);
    config.max_price = static_cast<std::int32_t>(high);
    if (config.window == 0) config.window = DEFAULT_WINDOW;
    return config;
}

// Says whether a job can run. Called before anything is constructed, because a wide band on v2.2.x
// or a huge window would ask for gigabytes.
inline bool fits(const bench_book_config& raw, std::string& reason) {
    if (raw.tick <= 0) {
        reason = "tick must be greater than zero";
        return false;
    }
    if (raw.min_price <= 0) {
        reason = "min price must be greater than zero";
        return false;
    }

    bench_book_config config = normalised(raw);
    if (config.min_price > config.max_price) {
        reason = "min price is above the max price";
        return false;
    }
    if (config.window > MAX_WINDOW) {
        reason = "window " + std::to_string(config.window) + " is above the limit of "
                + std::to_string(MAX_WINDOW);
        return false;
    }
    if ((config.window & (config.window - 1)) != 0) {
        reason = "window must be a power of two";
        return false;
    }

    std::uint64_t prices = static_cast<std::uint64_t>(
            (std::int64_t {config.max_price} - config.min_price) / config.tick) + 1;
    if (prices > MAX_BAND_PRICES) {
        reason = "band of " + std::to_string(prices) + " prices is above the limit of "
                + std::to_string(MAX_BAND_PRICES);
        return false;
    }

    return true;
}

// The same calls on every tag. The methods are inline and call the engine's out-of-line code directly.
class Book {
private:
    bench_book_config config_;
    EngineBook book_;

    static bench_book_config checked(const bench_book_config& config) {
        std::string reason;
        if (!fits(config, reason)) throw std::invalid_argument(reason);
        return normalised(config);
    }

    static EngineBook build(const bench_book_config& config) {
#if BENCH_API == 1
        (void)config;
        return EngineBook();
#else
        orderbook::BookConfig engine;
        engine.tickSize = config.tick;
        engine.minPrice = config.min_price;
        engine.maxPrice = config.max_price;
#if BENCH_API >= 3
        engine.windowSize = config.window;
#endif
#ifdef BENCH_FEED
        engine.feed = true;
#endif
        return EngineBook(engine);
#endif
    }

    // Out of line: a throw in the calls below keeps them from being inlined in the timed loops
    [[noreturn, gnu::noinline]] static void throwRejected(const char* message) {
        throw std::invalid_argument(message);
    }

    template<typename Result>
    [[gnu::always_inline]] static AddResult summarise(const Result& result) {
#if BENCH_API >= 4
        // Older tags throw on a bad order, and the harness counts that as an engine error
        if (result.state == orderbook::OrderState::rejected) throwRejected("order rejected");
#endif
        AddResult out;
        out.id = result.orderID;
        out.trades = static_cast<std::uint32_t>(result.trades.size());
        for (const auto& trade : result.trades) out.filled += trade.quantity;
        return out;
    }

    static EngineSide sideOf(bool sell) {return sell ? EngineSide::sell : EngineSide::buy;}

    // As the runner would: read after every call
    void drainEvents() {
#ifdef BENCH_FEED
        book_.clearEvents();
#endif
    }

#if BENCH_API == 1
    // v1 takes any positive price, so the adapter throws like v2 does
    void requireInBand(std::int32_t price) const {
        if (price < config_.min_price || price > config_.max_price || price % config_.tick != 0)
            throw std::invalid_argument("price outside the band");
    }
#endif

public:
    explicit Book(const bench_book_config& config)
        : config_ {checked(config)}, book_ {build(config_)}
    {}

    Book(const Book&) = delete;
    Book& operator=(const Book&) = delete;

    const bench_book_config& config() const {return config_;}

    std::size_t size() const {return book_.size();}

#ifdef BENCH_FEED
    bool feedOn() const {return book_.getBookConfig().feed;}
    std::size_t pendingEvents() const {return book_.events().size();}
#endif

    // 0 when the side is empty
    std::int32_t bestBid() const {
        auto order = book_.getBestBid();
        return order ? order->getPrice() : 0;
    }

    std::int32_t bestAsk() const {
        auto order = book_.getBestAsk();
        return order ? order->getPrice() : 0;
    }

    std::uint64_t levelQty(bool sell, std::int32_t price) const {
        return book_.getLevelQuantity(sideOf(sell), price);
    }

#if BENCH_API >= 2
    std::vector<Level> depth(bool sell, std::size_t levels) const {
        std::vector<Level> out;
        for (const auto& view : book_.getDepth(sideOf(sell), levels))
            out.push_back({view.price, view.quantity, view.count});
        return out;
    }
#endif

    [[gnu::always_inline]] AddResult add(std::uint32_t owner, bool ioc, bool sell, std::int32_t price,
            std::uint32_t qty) {
        EngineType type = ioc ? EngineType::IOC : EngineType::GTC;
#if BENCH_API == 1
        (void)owner;
        requireInBand(price);
        AddResult out = summarise(book_.addOrder(type, sideOf(sell), price, qty));
#else
        AddResult out = summarise(book_.addOrder(owner, type, sideOf(sell), price, qty));
#endif
        drainEvents();
        return out;
    }

    AddResult addFok(std::uint32_t owner, bool sell, std::int32_t price, std::uint32_t qty) {
#if BENCH_API == 1
        (void)owner;
        requireInBand(price);
        AddResult out = summarise(book_.addOrder(EngineType::FOK, sideOf(sell), price, qty));
#else
        AddResult out = summarise(book_.addOrder(owner, EngineType::FOK, sideOf(sell), price, qty));
#endif
        drainEvents();
        return out;
    }

    void cancel(std::uint64_t id) {
        book_.cancelOrder(id);
        drainEvents();
    }

    // False when the order is not in the book. A move gets a new ID, which goes in out.
    [[gnu::always_inline]] bool modify(std::uint64_t id, std::int32_t price, std::uint32_t qty, AddResult& out) {
#if BENCH_API == 1
        requireInBand(price);
#endif
        auto result = book_.modifyOrder(id, price, qty);
        drainEvents();
#if BENCH_API >= 4
        if (result.state == orderbook::OrderState::rejected) {
            if (result.rejectReason == orderbook::RejectReason::unknownOrder) return false;
            throwRejected("modify rejected");
        }
        out = summarise(result);
#else
        if (!result) return false;
        out = summarise(*result);
#endif
        return true;
    }
};

} // namespace bench
