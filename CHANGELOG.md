# Changelog

[Home](README.md) · [Guide](docs/guide.md) · [Market feed](docs/market-feed.md) · [Design](docs/design.md) · [Benchmarks](docs/benchmarks.md) · **Changelog**

## 3.0.0 (2026-12-22)

### Upgrading from 2.x

Everything below breaks code written for 2.x. Each item says what to change.

**Headers moved under `orderbook/` (#12).** The public headers are now `orderbook/orderbook.hpp`, `orderbook/types.hpp`,
`orderbook/trade.hpp`, `orderbook/order.hpp` and the new `orderbook/events.hpp`. The old paths are gone and nothing
forwards to them, so a bare `#include "orderbook.hpp"` no longer compiles. The internal headers (`pool.hpp`,
`order_queue.hpp`, `price_levels.hpp` and the rest) moved to `orderbook/detail/`; they are not part of the API. The
include directory is the same, `src/lib`.

```cpp
// before
#include "orderbook.hpp"

// after
#include "orderbook/orderbook.hpp"
```

`orderbook.hpp` also no longer includes `<optional>`. Code that got it through the book's header has to include it. It
now includes `<span>`, so the standard library has to have that header.

**`Quantity` is 64-bit (#7).** It is now `std::uint64_t`, so level totals no longer wrap at 2^32. The types that carry
it change with it: `LevelView::quantity`, `getLevelQuantity`, `Trade::quantity` and every quantity on an `Order`. Code
that stored one in a `std::uint32_t` narrows silently, or does not compile if it uses braces, and a `printf` with `%u`
is wrong. Use `Quantity`, or a 64-bit type, where a quantity is kept. `Trade` keeps its fields in the same order, so
code that builds or unpacks one by position still works, but a `Trade` and an `Order` now take 40 bytes instead of 32.

**`OrderStatus` is gone (#8).** `OrderResult::status` is replaced by `OrderResult::state`, an `OrderState`
(`newOrder`, `partiallyFilled`, `filled`, `cancelled`, `rejected`), plus a `CancelReason` and a `RejectReason`.
`OrderResult::cancelledOrders` is now `selfTradeCancelledIDs`. Where 2.x returned `ok` for several different outcomes,
the state now says which one it was:

```cpp
// before
OrderResult result = book.addOrder(1, OrderType::FOK, Side::buy, 100, 50);
if (result.status == OrderStatus::ok && result.trades.empty()) { /* rested? killed? no way to tell */ }
if (result.status == OrderStatus::selfTradeCancelledNewest) { /* ... */ }

// after
OrderResult result = book.addOrder(1, OrderType::FOK, Side::buy, 100, 50);
if (result.state == OrderState::cancelled && result.cancelReason == CancelReason::fillOrKill) { /* could not fill */ }
if (result.cancelReason == CancelReason::selfTrade) { /* ... */ }
```

| 2.x | 3.0 |
|---|---|
| `OrderStatus::selfTradeCancelledNewest` | `state == cancelled`, `cancelReason == selfTrade` |
| `OrderStatus::selfTradeCancelledOldest` | The incoming order keeps its own state; the resting orders cancelled are in `selfTradeCancelledIDs` |
| `ok` with no trades, an `IOC` or market order that found nothing | `cancelled` with `unfilled` |
| `ok` with no trades, a `FOK` that could not fill | `cancelled` with `fillOrKill` |
| `ok` with no trades, a `GTC` that rested | `newOrder` |
| `ok` with trades, an `IOC` or market order filled in part | `cancelled` with `unfilled`; `filledQuantity` says how much traded |
| `ok` with trades, a `GTC` whose remainder rested | `partiallyFilled` |
| `ok` with trades, an order filled completely | `filled` |

`OrderResult` also has a different layout, with `filledQuantity`, `restingQuantity` and `replacedOrderID` after
`orderID`. Code that builds one with positional braces, or unpacks it, has to change. The fields and states are in
[What every call returns](docs/guide.md#what-every-call-returns).

**A bad order is rejected, not thrown.** In 2.x an illegal price or a zero quantity threw `std::invalid_argument`. Now
`addOrder`, `addMarketOrder` and `modifyOrder` return a result with `state == rejected` and a `rejectReason`
(`priceBelowMinimum`, `priceAboveMaximum`, `priceOffTick`, `zeroQuantity`, `unknownOrder`), and the book does not
change. A rejected add uses no ID and has `orderID` 0. An invalid `BookConfig` still throws `std::invalid_argument`,
and an order sent to a moved-from book still throws `std::logic_error`. Code that ignores the result no longer finds out
that an order was refused, so check `state` where an exception used to do it.

```cpp
// before
try {
    book.addOrder(1, OrderType::GTC, Side::buy, 103, 10);   // off the tick
} catch (const std::invalid_argument&) { /* ... */ }

// after
OrderResult result = book.addOrder(1, OrderType::GTC, Side::buy, 103, 10);
if (result.state == OrderState::rejected) { /* result.rejectReason == RejectReason::priceOffTick */ }
```

**`cancelOrder` returns a `CancelResult`.** It returned `void`, and cancelling an ID that was not resting did nothing.
Now the result is `cancelled` with reason `requested`, and `filledQuantity` says how much the order had traded before.
It is smaller than an `OrderResult`: a cancel never trades, so it has no `trades` and no `restingQuantity`.
An ID that is not resting comes back `rejected` with `unknownOrder`. It takes an optional second argument, the
`CancelReason` (see Added). Code that ignores the return value keeps compiling.

**`modifyOrder` returns an `OrderResult`.** It returned `std::optional<OrderResult>`, empty for an unknown ID. Now an
unknown ID is a `rejected` result with `unknownOrder`, so `if (!result)`, `result->` and `*result` no longer compile.
The result describes the order after the call: a shrink in place keeps the ID and is `newOrder` or `partiallyFilled`
with `restingQuantity` set; a replace carries the new ID in `orderID` and the old one in `replacedOrderID`, and its
`filledQuantity` counts only the new order's trades. A modify to the same price and quantity returns the order as it
is. A bad price or quantity is rejected, not thrown. See
[Modifying and cancelling](docs/guide.md#modifying-and-cancelling).

```cpp
// before
if (std::optional<OrderResult> result = book.modifyOrder(id, 105, 20)) {
    for (const Trade& trade : result->trades) { /* ... */ }
    // result->orderID is the new ID if the order was replaced
}

// after
OrderResult result = book.modifyOrder(id, 105, 20);
if (result.state != OrderState::rejected) {
    for (const Trade& trade : result.trades) { /* ... */ }
    // result.replacedOrderID is the old ID if the order was replaced, 0 otherwise
}
```

**A shrunk order's start quantity goes down.** `modifyOrder` to a smaller quantity at the same price used to leave
`Order::getStartQuantity()` as it was. Now it is lowered by the amount removed, so it keeps the relation to
`getRemainingQuantity()` and to how much the order has traded. Code that read the original quantity of a shrunk order
from `getStartQuantity()` gets the smaller number.

Nothing else was renamed or removed. `BookConfig` has a new last field, `feed`, so positional construction still works.
The getters, `getDepth`, `setSelfTradePolicy` and the self-trade policies keep their names and behaviour. The namespace
has new names (`Added`, `Executed`, `Reduced`, `Cancelled`, `Change` and the rest under Added below), which can clash
with yours after a `using namespace orderbook`.

### Added

- The market feed (#37). With `BookConfig::feed` set, the book keeps a message for every change to its resting orders:
  `Added`, `Executed`, `Reduced` and `Cancelled` in `orderbook/events.hpp`, each wrapped in a `BookEvent` with a
  sequence number. `events()` reads them and `clearEvents()` empties them. The feed is off by default. See
  [Market feed](docs/market-feed.md).
- `getSnapshot()`, which returns every resting order of both sides in trading order, with the sequence of the last
  message it includes, so a reader that joins late can continue from the feed (#37).
- `OrderState`, `CancelReason` and `RejectReason`, and the fields `filledQuantity`, `restingQuantity`,
  `replacedOrderID` and `selfTradeCancelledIDs` on `OrderResult` (#8).
- `CancelResult`, what `cancelOrder` returns: `orderID`, `filledQuantity`, `state`, `cancelReason` and `rejectReason`.
- A reason argument on `cancelOrder`, `cancelOrder(id, CancelReason::expired)`, for a runner that expires day orders.
  The default is `requested`. The feed reports the old order of a replace as cancelled with `CancelReason::replaced`.

### Changed

- Memory at the end of a real trading day is about half of 2.3.1's: 43 MB instead of 83 on NVDA, 31 instead of 66 on
  QQQ and 37 instead of 78 on BTC, with 24 MB of each being the benchmark's own buffer. A new default book takes more,
  2.1 MB instead of 1.6, because a level takes 32 bytes instead of 24.
- Speed, against 2.3.1 with the feed off. A real day takes 1.3% more time per operation on NVDA and 0.7% on QQQ, both
  too close to the 1% limit for 6 rounds to settle, and 3.5% more on BTC. Adds are as fast or faster. A cancel is 9% to
  19% slower, depending on the book and the place in the queue, a shrink in place 19% to 27%, a sweep of one or two
  levels about 16% and an `IOC` at the best price 8%. The slowest 1 in 10,000 cancels takes 2.2 to 3.2 times as long.
  The feed adds 9.5% to 12.5% to a real day when it is on. See [Benchmarks](docs/benchmarks.md#results).
- The order table's memory follows the orders that rest, not the IDs issued (#46). A page now goes back when it is
  nearly empty: its last few orders move to an overflow map, and empty pages at the front of the table are dropped.
  A book that runs for a long time without being reset no longer grows with every order ever added.
- The overflow map for those orders is a new open-addressing map from order ID to node, `IDMap`. It is internal.
- Google Benchmark and the old benchmarks are gone. The benchmarks are a new harness that replays real days, see
  [Benchmarks](docs/benchmarks.md) (#22).

## 2.3.1 (2026-11-29)

Faster depth reads and matching. The public functions are the same as in 2.3.0.

- `getDepth` reserves room for 128 levels instead of 32, so a read of up to 128 levels allocates once.
- The `Order` constructor is defined in its header, so it can be inlined. `order.cpp` is gone; a build that lists the
  library's sources by hand has to drop it.
- The match is skipped when the opposite side's best price is beyond the limit, with one comparison instead of
  building a cursor.
- Measured alone against 2.3.0, the last two were each 2% to 4% faster on replays of real days, and a depth read of 100
  levels 2.4% to 4.5% faster.

## 2.3.0 (2026-11-27)

Free prices. The public functions are the same as in 2.2.1.

- The default band is every positive `Price`. The default `maxPrice` is the largest `Price`, rounded down to the tick;
  one set by hand is checked as it is. Prices of zero and below are still illegal (#39).
- `BookConfig::windowSize`, a new last field: how many prices the book keeps in its window. The default is 65,536. It
  must be a power of two, or the constructor throws `std::invalid_argument`.
- Prices outside the window rest in a map, so no legal price is rejected for being far from the market. The window
  moves with the market.
- A default book takes 1.6 MB instead of 2.4 MB and is created faster. Sweeps over many levels are slower, since
  levels outside the window cost a map search.
- Code that relied on a default book rejecting prices above 100,000 should set `maxPrice`.

## 2.2.1 (2026-11-25)

Bug fixes. Same public functions as 2.2.0.

- A book moved onto itself no longer crashes the next query (#25).
- An allocation that failed halfway through a call could leave an order with no quantity, lose a modified order or
  leave one that crashed the book when it traded. The book now stays usable (#28).
- `addMarketOrder` on a moved-from book throws `std::logic_error`, like `addOrder`, instead of doing nothing (#29).
- The tests were rewritten, split by subject, with a reference book that models self-trade prevention (#21, #30).

## 2.2.0 (2026-11-25)

Paged order table and price ladder. Same public functions as 2.1.0, on a faster engine.

- Orders are found by ID through a paged table, so nothing is hashed (#19).
- Price levels live in one array with a bitmap per side to find the next best price, replacing two sorted maps and
  two hash maps (#23).
- `Order`'s accessors and `fill` are in the header, so they can be inlined.
- `addOrder` was about 60% faster than in 2.1.0 and cancels about 80% faster.
- Adding an order to a moved-from book throws `std::logic_error`.
- Levels are created with the book: 24 bytes per legal price, so a very wide band takes a lot of memory.
- `orderbook.hpp` no longer includes `<map>` and `<functional>`.

## 2.1.0 (2026-11-24)

Order pool and intrusive queues. Same public functions and behaviour as 2.0.0, on a faster engine.

- Orders live in a memory pool the book owns, and each price level is an intrusive queue through them. This replaces a
  `std::shared_ptr` allocation and a `std::list` node per resting order.
- The address of a resting order is stable while it rests. Free slots are poisoned under AddressSanitizer, so reading an
  order after it left the book aborts with a report.
- `addOrder` was about 29% faster than in 2.0.0 and cancels about 50% faster.
- The aliases `OrderPointer` and `OrderPointers` are gone from `types.hpp`, with its `<list>` and `<memory>` includes.
- CI runs on every push.

## 2.0.0 (2026-11-15)

Final public API on the map-based engine. The last release of the `std::map` engine, and the point later releases are
measured against.

- `BookConfig`: a tick size and a legal price band. Prices off the tick or outside the band are rejected before
  anything changes.
- Owner IDs on every order, and the owner on each side of every trade.
- Self-trade prevention with `cancelNewest` and `cancelOldest`, a book-wide default and a policy per owner.
  `OrderResult` reports it in `status` and `cancelledOrders`.
- `getDepth`, the top levels of a side with price, total quantity and order count.
- The project can be used as a dependency with `add_subdirectory` or `FetchContent`, and defines only `orderbook_lib`.
- Everything is in `namespace orderbook`.
- Breaking: `addOrder` and `addMarketOrder` take the `OwnerID` first; `OrderResult` has two more fields; names moved
  into the namespace; `OrderBook` can be moved but not copied; `addMarketOrder` throws on zero quantity in every case;
  C++20 is required.

## 1.0.0 (2026-11-16)

First version, tagged after the fact so that 2.0.0 has something to be compared against.

- Price-time priority matching, with trades at the resting order's price.
- `GTC`, `IOC`, `FOK` and market orders.
- `addOrder`, `addMarketOrder`, `cancelOrder` and `modifyOrder`.
- `getLevelQuantity` and `getLevelCount`, from totals kept per level.
- No tick size, owners, self-trade prevention, depth read or namespace yet. `OrderBook` can be copied, and a copy
  shares state with the original.
