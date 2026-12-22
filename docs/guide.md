# Guide

[Home](../README.md) · **Guide** · [Market feed](market-feed.md) · [Design](design.md) · [Benchmarks](benchmarks.md) · [Changelog](../CHANGELOG.md)

How to use the book: creating one, sending it orders, reading what each call did and looking at what rests. The
whole API comes from one header, and everything it declares lives in `namespace orderbook`:

```cpp
#include "orderbook/orderbook.hpp"

using namespace orderbook;
```

The examples below assume the `using` line above.

## Using it from another CMake project

Pull it in with `FetchContent` and link `orderbook_lib`:

```cmake
include(FetchContent)

FetchContent_Declare(
    orderbook
    GIT_REPOSITORY https://github.com/wmarcos15/OrderBook.git
    GIT_TAG v3.0.0
)

FetchContent_MakeAvailable(orderbook)

target_link_libraries(my_target PRIVATE orderbook_lib)
```

That gives `my_target` the include path and compiles it as C++20, which the headers need. The tests, the benchmarks,
the example and GoogleTest are only set up when OrderBook is the top-level project, so none of them reach your build.

## What the book does and what whoever runs it does

The book is a backend. It is run by a firm (an exchange, a trading venue, a broker, a market simulator), never by a
trader directly. It matches the orders it is given, reports what happened and shows everything it holds, owners
included, to whoever holds it.

Everything else belongs to whoever runs it:

- **Access control.** The book trusts every call. Checking that an owner may send, cancel or modify an order is done
  before the call.
- **Who sees what.** Getters and the [market feed](market-feed.md) show owners. Removing them, private execution
  reports and market data entitlements or delays are done outside.
- **Trading rules.** Collars on market orders ([example below](#example-a-market-order-collar)), price limits,
  trading hours, halts.
- **Time.** The book has no clock. Day orders expire when the runner cancels them with `CancelReason::expired`.

## Creating a book

A book is created from a `BookConfig`. Every field has a default, so `OrderBook book;` works:

| Field | Default | Meaning |
|---|---|---|
| `tickSize` | `1` | Every price must be a multiple of it |
| `minPrice` | `tickSize` | Lowest legal price, at least one tick |
| `maxPrice` | largest `Price` on the tick | Highest legal price |
| `defaultSelfTradePolicy` | `cancelNewest` | What happens when an owner's orders would trade with each other ([below](#self-trade-prevention)) |
| `windowSize` | `65'536` | Prices kept in the fast window around the market, a power of two |
| `feed` | `false` | Announce every change ([Market feed](market-feed.md)) |

Designated initializers keep it readable, and any field left out keeps its default:

```cpp
OrderBook book(BookConfig {.tickSize = 5, .maxPrice = 1'000'000, .feed = true});
```

An invalid config throws `std::invalid_argument` with a message naming the rule it broke: a tick of zero or less,
a `minPrice` of zero or less, a band edge off the tick, `minPrice` above `maxPrice`, or a `windowSize` that is not a
power of two or is above 2^24. The config cannot change after the book is created; `getBookConfig()` returns it.

Prices are integers (`Price` is `std::int32_t`). What one unit is worth, a cent or a hundredth of a cent, is up to
whoever runs the book. Quantities are `std::uint64_t`.

Any legal price is accepted, however far it is from the market. Prices inside the window are the fast path; the
rest are kept in a map. Each window slot takes about 32 bytes, so the default window is about 2 MB per book.
[Design](design.md) explains how the window follows the market.

## Placing orders

```cpp
constexpr OwnerID ALICE = 1;
constexpr OwnerID BOB   = 2;

OrderResult ask = book.addOrder(ALICE, OrderType::GTC, Side::sell, 10'005, 50);
OrderResult bid = book.addOrder(BOB, OrderType::IOC, Side::buy, 10'010, 80);
OrderResult buy = book.addMarketOrder(BOB, Side::buy, 20);
```

Every order carries the `OwnerID` of whoever placed it. Owners are chosen by whoever runs the book; the book never
assigns them and needs no registration.

| Type | What it does |
|---|---|
| `GTC` | Trades what it can, and the rest rests in the book until it is filled or cancelled |
| `IOC` | Trades what it can at its price or better, and the rest is cancelled. Never rests |
| `FOK` | Trades its whole quantity at once, or nothing at all. Never rests |
| Market (`addMarketOrder`) | An `IOC` with no price limit: trades from the best price until it is filled or the other side is empty |

A market order has no protection against a thin book: it takes whatever price is there. A collar is the runner's
job, see the [example](#example-a-market-order-collar).

Each accepted order gets the next ID, starting at 1. IDs are never reused, and 0 is never an ID. A rejected order
uses no ID.

## What every call returns

`addOrder`, `addMarketOrder` and `modifyOrder` return an `OrderResult`, which says what state the order is in after the
call, like an execution report:

| Field | Meaning |
|---|---|
| `orderID` | The order's ID. For a rejected add, 0; for a rejected cancel or modify, the ID that was given |
| `state` | `newOrder`, `partiallyFilled`, `filled`, `cancelled` or `rejected` |
| `cancelReason` | Why it was cancelled; `none` unless `state` is `cancelled` |
| `rejectReason` | Why it was rejected; `none` unless `state` is `rejected` |
| `filledQuantity` | How much the order has traded in all its life |
| `restingQuantity` | How much of it rests in the book after the call, 0 if none |
| `trades` | The trades this call made |
| `selfTradeCancelledIDs` | Own resting orders the book cancelled to prevent a self-trade |
| `replacedOrderID` | For a modify that replaced the order, the old ID; 0 otherwise |

`cancelOrder` returns a `CancelResult`, which has only the first five fields. A cancel never trades, leaves nothing
resting and replaces nothing.

A rejected result has both quantities at 0. After a rejected modify the order still rests as it was, and `getOrder`
says with how much.

The states:

| State | When |
|---|---|
| `newOrder` | It rests and has not traded |
| `partiallyFilled` | It has traded part, and the rest rests |
| `filled` | It has traded all of it |
| `cancelled` | It is gone, with `cancelReason` saying why. It may have traded first: check `filledQuantity` |
| `rejected` | It was refused, with `rejectReason` saying why. Nothing in the book changed |

The reasons:

| `CancelReason` | When |
|---|---|
| `unfilled` | The remainder of an `IOC` or market order |
| `fillOrKill` | A `FOK` that could not fill completely |
| `selfTrade` | Self-trade prevention stopped the order |
| `requested` | `cancelOrder` with no reason given |
| `expired` | `cancelOrder` with this reason, for orders the runner expires |
| `replaced` | The old order of a modify that replaced it, as the [market feed](market-feed.md) reports it. A modify's own result describes the new order |

| `RejectReason` | When |
|---|---|
| `priceBelowMinimum` | The price is below `minPrice` |
| `priceAboveMaximum` | The price is above `maxPrice` |
| `priceOffTick` | The price is not a multiple of `tickSize` |
| `zeroQuantity` | The quantity is 0 |
| `unknownOrder` | `cancelOrder` or `modifyOrder` with an ID that is not resting: never issued, already filled or already cancelled |

When an order breaks more than one rule, the price is reported first, then the quantity. A modify reports an unknown
ID before anything else.

## Matching

Matching follows price-time priority: an incoming order trades with the best price on the other side first, and at
one price with the order that arrived first. A buy crosses while its price is at or above the best ask, a sell while
its price is at or below the best bid. Every trade happens at the resting order's price.

An incoming order that crosses makes one `Trade` per resting order it hits:

| Field | Meaning |
|---|---|
| `bidID`, `askID` | The buy order and the sell order |
| `price` | The resting order's price |
| `quantity` | How much traded |
| `bidOwner`, `askOwner` | The owner on each side |

`printTrades(result.trades)` prints them, which helps while trying things out.

## Modifying and cancelling

`modifyOrder(id, newPrice, newQty)` changes a resting order. The new quantity is what should be left in the book,
compared with what is left now, not with what the order started with:

| Change | Result |
|---|---|
| Same price, same quantity | Nothing changes |
| Same price, less quantity | Shrinks in place: same ID, same place in the queue |
| A new price, or more quantity | Replaced: the old order is cancelled and a new one is added with a new ID |

A replaced order goes to the back of the queue at its price, and may trade like any new order. Its result carries
the new ID in `orderID` and the old one in `replacedOrderID`, and `filledQuantity` counts only the new order's
trades. The owner and the type stay the same.

Take an order of 100 that has traded 40, so 60 rest: a modify to 50 at the same price shrinks it and keeps its ID; a
modify to 80 replaces it.

A rejected modify leaves the order exactly as it was.

`cancelOrder(id)` removes a resting order. The `CancelResult` is `cancelled` with reason `requested`, and
`filledQuantity` says how much it had traded before. A reason can be given, which is how a runner expires day orders:

```cpp
book.cancelOrder(id, CancelReason::expired);
```

## Self-trade prevention

An owner's incoming order never trades with that owner's own resting order. A policy decides what happens instead:

| Policy | What happens |
|---|---|
| `cancelNewest` | The incoming order stops. Trades it already made stand, the rest is cancelled with reason `selfTrade` and never rests |
| `cancelOldest` | The own resting order is cancelled, its ID goes into `selfTradeCancelledIDs`, and matching goes on |

The book never skips an own order to trade behind it, because that would trade through a better price.

The book-wide default is `BookConfig::defaultSelfTradePolicy`. Each owner can override it, at any time:

```cpp
book.setSelfTradePolicy(ALICE, SelfTradePolicy::cancelOldest);
```

The incoming owner's policy is the one used, read when the order matches. A `FOK` applies it before trading: with
`cancelNewest`, if it would reach an own order before filling, it is cancelled with reason `selfTrade` and nothing
trades; with `cancelOldest`, own orders do not count towards filling it, and those it reaches are cancelled as it
trades.

## Looking at the book

| Call | Returns |
|---|---|
| `size()`, `empty()` | How many orders rest, and whether none do |
| `getBestBid()`, `getBestAsk()` | The first order at the best price, or `nullptr` if that side is empty |
| `getOrder(id)` | A resting order, or `nullptr` |
| `getLevelQuantity(side, price)` | The total quantity resting at a price, 0 if none |
| `getLevelCount(side, price)` | How many orders rest at a price |
| `getDepth(side, levels)` | Up to `levels` price levels, best first, each a `LevelView` with `price`, `quantity` and `count` |
| `getSnapshot()` | Every resting order of both sides, best price first and in queue order ([Market feed](market-feed.md#joining-late)) |
| `getBookConfig()` | The config the book was created with |
| `getSelfTradePolicy(owner)` | The policy that owner gets |

`getDepth` reads the totals kept per level, so it costs the same however many orders rest at each one. `getSnapshot`
walks every resting order.

An `Order` has `getID()`, `getOwnerID()`, `getType()`, `getSide()`, `getPrice()`, `getStartQuantity()`,
`getRemainingQuantity()` and `isFilled()`:

```cpp
if (const Order* best = book.getBestBid()) {
    std::cout << best->getRemainingQuantity() << " @ " << best->getPrice() << '\n';
}

for (const LevelView& level : book.getDepth(Side::sell, 5)) {
    std::cout << level.price << ": " << level.quantity << " in " << level.count << " orders\n";
}
```

## Guarantees

**One thread.** The book has no locks. Call it from one thread at a time; then nothing changes between two calls,
so a price read with one call is still the price when the next call arrives.

**Pointers into the book.** `getOrder`, `getBestBid` and `getBestAsk` return pointers into the book. One stays valid
until its order leaves the book (filled, cancelled, or replaced by a modify) or the book is moved or destroyed. A
shrink changes the order in place, so the pointer stays valid and shows the new quantity. Copy what you need if it
has to outlive the order.

**The feed's span.** `events()` is valid until the next call that changes the book, `clearEvents()` included.

**Errors.** A bad order is not an error: it comes back `rejected` and nothing changes. Exceptions are left for:

- `std::invalid_argument`: an invalid `BookConfig`.
- `std::logic_error`: an order sent to a moved-from book. One with an illegal price, or a market order of 0, is
  rejected as usual. Cancels and modifies on it come back `rejected` with `unknownOrder`, since it holds no orders.
  Assigning a new book to it makes it usable again.
- `std::bad_alloc`: memory ran out during the call. The book stays consistent. Trades and self-trade cancels made
  before the failure stand, and only the [market feed](market-feed.md) reports them, since the call returns no result.
  If there were none, an add leaves nothing behind but a used ID, and a modify keeps the original order. If a modify
  had already traded or cancelled an own order, the original order is gone too, and what was left of the new one does
  not rest.

**Copies and moves.** A book can be moved, not copied: its orders point into its own memory.

## Example: a market order collar

A plain market order takes whatever price is there, so a thin book can fill it far from the market. Exchanges
collar them: the order may trade only up to a set distance from the best price. With this book that is a market buy
turned into an `IOC` limit order a set percentage above the best ask, rounded down to the tick:

```cpp
#include "orderbook/orderbook.hpp"

#include <algorithm>
#include <cstdint>

using namespace orderbook;

constexpr std::int64_t COLLAR_PERCENT = 5;

OrderResult addCollaredMarketBuy(OrderBook& book, OwnerID owner, Quantity qty) {
    const Order* bestAsk = book.getBestAsk();

    // Nothing to buy: the market order comes back cancelled, unfilled
    if (bestAsk == nullptr) return book.addMarketOrder(owner, Side::buy, qty);

    const BookConfig& config = book.getBookConfig();

    // 64 bits, since the price times 105 can overflow a Price
    std::int64_t limit = std::int64_t {bestAsk->getPrice()} * (100 + COLLAR_PERCENT) / 100;
    limit -= limit % config.tickSize;
    limit = std::min<std::int64_t>(limit, config.maxPrice);

    return book.addOrder(owner, OrderType::IOC, Side::buy, static_cast<Price>(limit), qty);
}
```

The best ask is on the tick, so rounding down never takes the limit below it. The book is single-threaded, so
nothing changes between reading the best ask and sending the order. A sell is the mirror image: the best bid, a set
percentage below, rounded up to the tick and kept at or above `minPrice`.

---

Next: [Market feed](market-feed.md)
