# OrderBook

[![CI](https://github.com/wmarcos15/OrderBook/actions/workflows/ci.yml/badge.svg)](https://github.com/wmarcos15/OrderBook/actions/workflows/ci.yml)

A price-time priority limit order book and matching engine in C++20, with a
GoogleTest suite (900+ tests) and a benchmark harness that replays real
trading days and compares versions of the engine, and a worked example of
using those measurements to decide what to change.

| Operation | v2.1.0 engine | With the order table | Change |
|---|---|---|---|
| `addOrder` (crossing two-sided flow, includes matching) | 105.1 ns | **73.2 ns** | −30% |
| `cancelOrder` — order exists, cancelled in ID order | 23.3 ns | **5.7 ns** | −75% |
| `cancelOrder` — order exists, cancelled in random order | 231.4 ns | **61.3 ns** | −74% |
| `cancelOrder` — order does not exist | 2.0 ns | **1.2 ns** | −40% |
| `modifyOrder` — quantity reduced in place | 8.6 ns | **6.7 ns** | −22% |
| `modifyOrder` — price changed (cancel + re-add) | 48.7 ns | **23.8 ns** | −51% |
| Crossing order — each extra price level swept | +74 ns | **+57 ns** | −23% |
| Crossing order — each extra resting order filled | +37 ns | **+20 ns** | −45% |

These numbers come from the old Google Benchmark suite, which was removed in
[#22](https://github.com/wmarcos15/OrderBook/issues/22). They are not
comparable with the new harness. Single-threaded, Apple M2 Max, Release
build. Both columns were measured back
to back on 2026-11-25, the first on the v2.1.0 engine, which finds orders
through a hash map, and the second on the engine with the order table, where
an order's ID says where its pointer is. **The current engine is newer than
these numbers**: v2.3.0 keeps the price levels in a
[moving window](#core-data-structures) instead of an array with one level per
price, and is measured against v2.2.1 in
[its own section](benchmarks/old/README.md#results-the-price-window). The step
before this one, the
[order pool](benchmarks/old/README.md#results-the-order-pool-and-intrusive-queues), had already taken
29% off `addOrder` and 52% off `cancelOrder`; it was measured on another day,
and only numbers from the same session compare. [Benchmarks](#benchmarks) has
the method of the new harness, and [benchmarks/old](benchmarks/old/README.md)
has the old results, the matching-cost curves and a breakdown of where the
time goes.

![Benchmark results](benchmarks/old/benchmark_plot.png)

---

## Contents

- [What it does](#what-it-does)
- [Usage](#usage)
- [Design](#design)
- [Building](#building)
- [Benchmarks](#benchmarks)
  - [Method](#method)
  - [Running the benchmarks](#running-the-benchmarks)
  - [Inputs](#inputs)
- [Project structure](#project-structure)
- [Future work](#future-work)

---

## What it does

- **Price-time priority matching.** Best price first; at equal price, the
  order that arrived first fills first. Trades execute at the resting order's
  price.
- **Order types:** `GTC` (rests until cancelled), `IOC` (fills what it can,
  discards the rest), `FOK` (fills completely or does nothing), and market
  orders.
- **Operations:** `addOrder`, `addMarketOrder`, `cancelOrder`, `modifyOrder`.
  Cancel and in-place quantity reduction are O(1), with no lookup by price
  except when a cancel empties its level.
- **Configurable price grid.** A `BookConfig` sets the tick size, the legal
  price band and the size of the window of price levels the book keeps around
  the market. Prices off the tick or outside the band are rejected before
  anything in the book changes; any other price is accepted, however far it is
  from the market.
- **Owner IDs.** Every order carries the `OwnerID` of whoever placed it, and
  every trade records the owner on each side, so fills can be attributed to
  both the aggressor and the resting order.
- **Self-trade prevention.** An owner's incoming order never trades against
  that owner's own resting order. A policy decides what happens instead:
  `cancelNewest` drops the incoming order, `cancelOldest` cancels the resting
  one and keeps matching. The book has a default policy and each owner can
  override it.
- **Depth queries from aggregates** — `getLevelQuantity`, `getLevelCount` —
  kept per level and maintained incrementally, never by walking a level.
- **Depth snapshot.** `getDepth` returns the top N levels of a side in one
  call, best level first, each with its price, total quantity and order
  count.
- **900+ unit tests**: book state (resting, level data, cancel, modify,
  argument validation, book configuration, owners, depth snapshot, copy and
  move), matching semantics (GTC partial/full fills and sweeps, time priority,
  trade contents and owners, IOC, FOK, market orders, self-trade prevention),
  random runs against a simple reference book, and the internal structures the
  book is built on: the order pool, the intrusive queue, the order table, the
  bitmap, the side index, the price window and the maps outside it.
- **Benchmark harness** that replays real Nasdaq and Coinbase days and
  single-operation scenarios against one library per release, and reports
  whether a version is faster or slower with a confidence interval.

---

## Usage

The library is `orderbook_lib`; include `orderbook.hpp` and you get the whole
API. Everything it declares lives in `namespace orderbook`, so its `Order`,
`Trade`, `Price` and the rest cannot clash with types of the same name in
your own code. The examples below import the namespace to stay short. To
link the library from your own project, see
[Using it from another CMake project](#using-it-from-another-cmake-project).

```cpp
#include "orderbook.hpp"

using namespace orderbook;   // or qualify: orderbook::OrderBook, orderbook::Side, ...

OrderBook book;
constexpr OwnerID ALICE = 1, BOB = 2;

// Alice rests a sell at 10 001 for 50.
OrderResult ask = book.addOrder(ALICE, OrderType::GTC, Side::sell, 10'001, 50);

// Bob's buy at 10 002 for 80 crosses: 50 fill at the resting price (10 001),
// the remaining 30 rest at 10 002. The trade records Bob as bidOwner and
// Alice as askOwner.
OrderResult bid = book.addOrder(BOB, OrderType::GTC, Side::buy, 10'002, 80);
printTrades(bid.trades);   // [✓] MATCH | BUY #2 vs SELL #1 @ €10001 | 50 units traded

book.getLevelQuantity(Side::buy, 10'002);   // 30
book.getBestBid()->getRemainingQuantity();  // 30
book.getDepth(Side::buy, 5);                // { {10'002, 30, 1} }: price, quantity, order count

// Reducing quantity at the same price keeps the order's queue position
// and its ID. Any other change is a cancel + re-add and returns a new ID.
book.modifyOrder(bid.orderID, 10'002, 10);

book.cancelOrder(bid.orderID);
```

A book can also be created with a `BookConfig` that restricts which prices
are legal. Every field has a default (tick 1, band 1 to 2,147,483,647, a
window of 65,536 prices), so `OrderBook book;` above uses those. A tick can be
set on its own: `BookConfig{.tickSize = 7}` gives a band from 7 to the largest
multiple of 7:

```cpp
// Prices must be multiples of 5 between 9 000 and 11 000 (edges included).
OrderBook book(BookConfig{.tickSize = 5, .minPrice = 9'000, .maxPrice = 11'000});

book.addOrder(BOB, OrderType::GTC, Side::buy, 10'005, 10);   // OK
book.addOrder(BOB, OrderType::GTC, Side::buy, 10'003, 10);   // throws: not on tick
book.addOrder(BOB, OrderType::GTC, Side::buy, 11'005, 10);   // throws: above maxPrice

book.getBookConfig().tickSize;   // 5
```

The window is the part of the band the book keeps in an array. It does not
limit which prices are legal, only how the book stores them, and the size must
be a power of two, at most 2^24 (16,777,216). Each slot takes 24 bytes, so the
default window takes 1.6 MB and the largest one 400 MB:

```cpp
// A smaller window takes less memory, and moves more often.
OrderBook small(BookConfig{.windowSize = 4'096});
```

The edges of the `Price` range mean "to the edge": a `minPrice` of 1 is rounded
up to the tick and a `maxPrice` of the largest `Price` is rounded down to it,
whether they are the defaults or set by hand. Any other edge is checked as it
is. `getBookConfig()` returns the config as given, after that rounding. Its
`windowSize` is the size asked for: a band narrower than the window uses fewer
slots.

Self-trade prevention is on by default. The policy comes from
`BookConfig::defaultSelfTradePolicy` (`cancelNewest` unless set otherwise)
and can be overridden per owner:

```cpp
OrderBook book;

// Alice rests a sell, then sends a buy that would cross it.
OrderResult ask = book.addOrder(ALICE, OrderType::GTC, Side::sell, 10'001, 50);
OrderResult bid = book.addOrder(ALICE, OrderType::GTC, Side::buy, 10'001, 75);

bid.trades.empty();   // true: no trade against her own order
bid.status;           // OrderStatus::selfTradeCancelledNewest
// cancelNewest: the buy is dropped, the sell still rests with 50.

book.setSelfTradePolicy(ALICE, SelfTradePolicy::cancelOldest);
bid = book.addOrder(ALICE, OrderType::GTC, Side::buy, 10'001, 75);

bid.status;           // OrderStatus::selfTradeCancelledOldest
bid.cancelledOrders;  // { ask.orderID }: the resting sell was cancelled
// cancelOldest: matching carries on, and the 75 left over rest at 10 001.
```

The first example and the self-trade one are [`src/main.cpp`](src/main.cpp),
built as the `orderbook` target — run `./build/src/orderbook` to see them
execute.

Semantics worth knowing:

- `getDepth(side, levels)` returns the levels **best first**: bids from the
  highest price down, asks from the lowest price up, so element 0 is always
  the level `getBestBid()` / `getBestAsk()` sits on. Only prices that hold
  orders appear; an empty price between two levels is skipped, not reported
  with quantity 0. `levels` is a maximum: a side with fewer levels returns
  all it has, and an empty side or `levels == 0` returns an empty vector.
  Quantities are what is still resting, added over all owners. The result is
  a copy, so it does not change when the book does.
- The total quantity of a level is a 32-bit number, so `getLevelQuantity` and
  `getDepth` report a wrapped one for a level that holds more than
  4,294,967,295 units. Matching does not use it and is not affected.
- Owner IDs are chosen by the caller and passed as the first argument of
  `addOrder` / `addMarketOrder`; the book only stores them and copies them
  onto trades. A `modifyOrder` keeps the original owner, including when it
  becomes a new order with a new ID.
- Order IDs are assigned by the book (`1, 2, 3, …`) and returned in `OrderResult`.
  A `modifyOrder` that changes price or increases quantity loses time priority
  and returns a **new** ID; the old one is gone.
- `addOrder` / `modifyOrder` throw `std::invalid_argument` on zero quantity,
  or on a price below `minPrice`, above `maxPrice`, or not a multiple of
  `tickSize`. Zero and negative prices are never legal. Any other price is, and
  rests wherever it is: a price far from the market is stored in a map and
  costs more than one inside the window (see
  [The price window](#core-data-structures)). `addMarketOrder` throws on zero
  quantity too. A rejected
  `addOrder` or `addMarketOrder` consumes no ID; a rejected `modifyOrder`
  leaves the original order exactly as it was.
- An `OrderBook` cannot be copied, only moved. Its internal entries point
  into its own price levels, so a copy would share state with the original;
  copying is a compile error rather than a silent bug. Pass a book by
  reference, or `std::move` it. A book that has been moved from is empty, and
  `addOrder` and `addMarketOrder` on it throw `std::logic_error`.
- If memory runs out, the call throws `std::bad_alloc` and the book stays
  usable. What the call had already traded stays traded, and own orders it had
  cancelled as self-trades stay cancelled, but neither is reported. If it had
  done neither, nothing has changed except that an ID may have been used.
- The `OrderBook` constructor throws `std::invalid_argument` if the config is
  inconsistent: `tickSize` or `minPrice` not positive, `minPrice` above
  `maxPrice`, either band edge not a multiple of `tickSize`, or a `windowSize`
  that is zero, not a power of two (the message names the nearest powers of
  two) or above 2^24. A `minPrice` of 1 is rounded up to the tick and a
  `maxPrice` of the largest `Price` is rounded down to it, default or not;
  any other edge is checked as it is. `modifyOrder` returns `std::nullopt` for an unknown ID.
  `cancelOrder` on an unknown ID is a silent no-op.
- A market order is converted internally to an `IOC` limit order at the edge
  of the price band, so it sweeps everything available and discards any
  residual. With the default band that is any price up to the largest `Price`.
  Against an empty opposite side it returns an ID and no trades. The book puts
  no limit on how far a market order can reach: a collar is for whoever runs
  the book to apply
  ([issue #20](https://github.com/wmarcos15/OrderBook/issues/20)).
- `FOK` is checked before touching the book, so a rejected FOK leaves the
  book untouched. It still consumes an order ID, which comes back in
  `OrderResult` alongside an empty trade list.
- A self-match is an incoming order meeting a resting order with the same
  `OwnerID`. It never produces a trade. Under `cancelNewest` matching stops
  there and whatever is left of the incoming order is dropped, even for a
  `GTC`. Under `cancelOldest` the resting order is cancelled and matching
  continues, so a `GTC` remainder rests as usual. Fills made before the
  self-match are kept under both policies. Own orders are never skipped over:
  that would trade through a better price.
- `OrderResult::status` says what prevention did to the caller's order.
  `selfTradeCancelledNewest` means the incoming order was stopped at an own
  order and dropped, so it is not in the book. `selfTradeCancelledOldest`
  means own resting orders were cancelled and the incoming order carried on
  as normal. `ok` means prevention did not fire. One call can only report
  one of them, because a self-match has a single owner and so a single
  policy. `OrderResult::cancelledOrders` lists the resting orders the book
  cancelled, in the order it reached them; it is only non-empty under
  `cancelOldest`.
- The policy is read when the self-match happens, not when an order was
  placed. Changing an owner's policy therefore also applies to that owner's
  orders already resting in the book.
- A `modifyOrder` that changes price or increases quantity is a new order, so
  it is the newest one. Under `cancelNewest`, a modify that crosses the
  owner's own opposite order cancels the original and drops the replacement:
  the result says `selfTradeCancelledNewest` and the order is gone from the
  book.
- The `FOK` check follows the owner's policy, so it predicts what matching
  will do. Under `cancelOldest` the owner's own resting orders do not count
  as liquidity. Under `cancelNewest` only the liquidity ahead of the owner's
  first own order counts. A rejected `FOK` cancels nothing under either
  policy. It reports `selfTradeCancelledNewest` when the check stopped at an
  own order, and `ok` when the book simply did not hold enough.

---

## Design

### Core data structures

```cpp
detail::Pool<detail::OrderNode> pool_;    // every resting order lives in here

detail::PriceLevels             levels_;  // the window, and the levels outside it
detail::OrderTable<>            orders_;  // ID -> OrderNode*

class PriceLevels {
    Window              window_;    // a ring of levels around the market
    unique_ptr<Outside> outside_;   // everything beyond it
};

struct Outside {
    NodePool nodes;                                    // where the maps' nodes come from
    std::map<Price, Level, std::greater<Price>> bids;  // below the window
    std::map<Price, Level, std::less<Price>>    asks;  // above the window
};

struct Level {                // everything about one price, 24 bytes
    OrderQueue queue;         // { head, tail }
    LevelData  data;          // { qty, count }
};

struct OrderNode {            // one pool slot, 64 bytes: one cache line
    Order       order;
    OrderNode*  prev;         // neighbours in the level's queue
    OrderNode*  next;
    OrderQueue* level;        // the queue this node is in
    LevelData*  levelData;    // that level's aggregates
};
```

**The price window.** `BookConfig` fixes the legal prices, but the book does
not keep a level for each of them. It keeps a ring of `Level`s, one for each of
`windowSize` consecutive ticks around the market (65,536 by default). A price's
tick is `price / tickSize`, its position in the window is `tick - base`, where
`base` is the tick the window starts at, and the slot its level lives in is
`tick & (size - 1)`, which is why the size is a power of two. Inside the window
nothing is searched, and a price that starts or stops being used allocates and
frees nothing. Slots depend only on the tick, so when the window moves, the
levels that stay in it keep their slots. Both sides share the ring, since a
price never holds buys and sells at once: they would have traded. Each level
is a FIFO queue, so time priority is queue order, and its totals are updated
on every add, fill, cancel and modify, which is what makes the level queries
cheap.

A band narrower than the window gets a window as wide as the band, rounded up
to a power of two, starting at the band's start. It never moves and nothing is
ever outside it. A band wider than the window costs no more memory than the
window does.

Each side has a bitmap that says at which positions it has orders, and
remembers its best one. When the best level empties, the next one is the next
bit that is on, found 64 positions at a time. A second, smaller bitmap says
which 64-bit words are not zero, so a long gap is jumped instead of walked.
Both bitmaps are updated only when a level gets its first order or loses its
last one, and when the window moves they move with it.

**The levels outside.** A legal price outside the window rests like any other.
Its level is an entry in one of two `std::map`s: the bids that are below the
window and the asks that are above it. The rule is that no ask is below the
window and no bid above it, and it is what makes each side one chain, the
levels of the window from the best one on and then those of its map. Finding
the best level, the next one, `getDepth`, the `FOK` check and a sweep all walk
that chain, and matching compares prices, never positions.

The maps take their nodes from a `NodePool`: chunks of 64 blocks, then 128,
doubling up to 4096, never given back until the book is destroyed. A new far
price allocates only when the pool has no free block, and a failed allocation
leaves the pool as it was. It is our own pool because the standard one,
`std::pmr::unsynchronized_pool_resource`, is not safe against a failing
upstream allocation on GCC (the process terminates or the pool is corrupted),
and a call that throws must leave the book unchanged. The pool and the maps sit
behind one pointer, so moving the book never copies a node.

**Moving the window.** The window follows the market, but not every order does.
It moves only when an order that is about to rest is not behind the best of its
side (or its side is empty) and lands outside the window or within an eighth of
its size from either edge. It is then centred on the midpoint of the two best
prices, or on the one best if the other side is empty, and kept inside the
band. A best price that moves away by itself, because its orders were cancelled
or filled, does not move the window, and neither does a market order or any
order that does not rest.

A move has two steps. First it makes a map entry for every level that leaves
the window, which can allocate; if that fails, the entries already made are
removed and nothing has changed. Then it moves the levels out, shifts the
window and brings in the map entries that now fall inside it, and none of that
can throw. Moving a level copies it and rewrites the pointers of each order in
it, so it costs per order and per level. A move that pushes 56
levels out, a typical book, takes about 1 µs; 1,060 levels take 33 µs, and
32,768 levels, every slot of one side's half of the window, take 2.9 ms. A
move where every slot leaves would need a market that jumps past both full
sides, which cannot happen without them trading first. That is how it behaves today and it
may change: a faster tree for the outside is
[issue #38](https://github.com/wmarcos15/OrderBook/issues/38).

**The pool.** A resting order is one `OrderNode` in a `Pool`. The pool asks
the system for memory in chunks of 4096 slots, rarely, and hands the slots out
itself: free slots form a chain, with the link stored inside the free slot
(the slot is a union of a live node and a link), so taking a slot is popping
the head of the chain and returning one is pushing it back, with no `malloc`
or `free` in between. Chunks never move, so the address of an order is stable
for as long as it rests, which is also what lets `getBestBid` and `getOrder`
return plain pointers. The pool never gives memory back until the book is
destroyed. It is not copyable, so the book is not either, and its move is
written by hand so that a moved-from pool does not share slots with the new
one.

**The queues.** The nodes carry their own `prev` and `next`, so a level's
queue is only a `head` and a `tail` pointer: it allocates nothing and owns
nothing, it threads through nodes that live in the pool. Pushing at the back,
popping the front and unlinking from the middle are a few pointer writes
each.

**The order table.** `orders_` maps an ID to its node. The book hands out IDs
in sequence, so there is nothing to hash: the table is a list of pages of 4096
pointers, `id / 4096` says which page and `id % 4096` which slot in it. Both
compile to one shift and one mask. An order that is gone leaves a null in its
slot, and since an ID is never used twice, looking it up finds nothing from
then on. What is reused is the memory: every page has a count of its live
orders, and when it reaches zero the page goes to a pile of spare ones,
already all null, for a later range of IDs to take. Adding an order therefore allocates nothing for
its lookup, except for a new page when the pile is empty.

The ring never grows and a map entry never moves, so a level stays where it is
until a window move takes it out or brings it in, and the node's `level` and
`levelData` pointers stay valid in between. The move rewrites them for the
nodes of every level it relocates. The result is that `cancelOrder` looks
nothing up by price unless the level empties: it goes from the ID to the node,
unlinks it through its own neighbours, and gives the slot back.

**Lifetimes are managed by hand.** The book owns an order from the moment it
rests until it is filled or cancelled, and ownership is never shared, so
nothing counts references. The price of that is a rule: every order that
leaves the book is released exactly once, last, and nothing reads it
afterwards. A stale pointer into a pool is not memory the system considers
freed, so the usual sanitizers would not notice it. Under AddressSanitizer
the pool therefore poisons every free slot, and reading one aborts with a
use-after-poison report; the CI sanitizer job runs the whole test suite that
way.

### Matching

`match()` loops while the incoming order has remaining quantity and the
opposite side's best level is at or through its limit price. Each iteration
fills against the front of the best level, records a `Trade{bidID, askID,
price, quantity, bidOwner, askOwner}` at the resting price, and pops the resting order if it is
now filled. An emptied level leaves its side's bitmap, or its map, immediately,
so the best level always has orders. The best level is compared with the limit
by price, whether it is in the window or in a map, so a sweep goes from one to
the other without noticing. Matching never moves the window: only an order that
rests does.

Before filling, each iteration compares the two owners. That one integer
comparison is all a normal match pays for self-trade prevention; the policy
lookup only happens on an actual self-match. `cancelNewest` ends the loop,
and `cancelOldest` removes the resting order, without looking it up again,
and lets the loop ask for the best level again.

### Complexity

*W* is the number of 64-bit words in a side's summary bitmap: 16 for the
default window of 65,536 prices. It only matters when a level empties and the
next one is far away, and *W* depends on the size of the window, not on the
number of orders. *F* is the number of levels in the map of a side, and *L* the
number of levels that change place in a window move.

| Operation | Complexity | Notes |
|---|---|---|
| `addOrder`, price in the window | O(1) + matching | the position is computed from the price; each match iteration is O(1) |
| `addOrder`, new price outside | O(log *F*) + matching | one map entry, from the node pool |
| A window move | O(*L* log *F*) | a map entry for each level that leaves, and one erased for each that comes in; the bitmaps are shifted |
| `cancelOrder` | O(1) | table lookup, unlink through the node's own links, totals update via stored pointer; O(log *F*) more if it empties a level outside |
| A level becomes empty | O(W) at worst | finding the next best level; O(1) if it is in the same word |
| `modifyOrder` (qty down) | O(1) | table lookup, `fill()`, totals update via stored pointer |
| `modifyOrder` (otherwise) | cancel + add | |
| `canFullyFill` (FOK check) | O(orders in price range) | walks single orders, because what counts depends on who owns each one |
| `getLevelQuantity` / `getLevelCount` | O(1) in the window, O(log *F*) outside | position from the price, after checking that the side has orders there; a map search outside |
| `getDepth` | O(levels returned) | walks the side's bitmap from the best position and reads each level's totals; never walks the orders. A long gap costs up to O(W), and each level outside costs O(log *F*) |
| `getBestBid` / `getBestAsk` | O(1) | the stored best position, or the first entry of the map if the window holds none |
| `getOrder` | O(1) | table lookup |

### Trade-offs

**A window plus two maps, not an array of levels and not one map.** A
`std::map` costs a search for every price and an allocation for every new one.
An array with a `Level` for every legal price costs a calculation, but it takes
24 bytes for each price whether it is used or not, so memory grows with the
band: about 2.4 MB for 100,000 prices and 24 MB for a million, and a very wide
band could take gigabytes, which is why the band had to be small and known in
advance. The window keeps the array for the prices where almost all the orders
are, near the market, and the maps hold the rest. Memory depends on the window
and not on the band: 1.6 MB for a default book, against
2.4 MB for the array in v2.2.1, and creating one takes
32 µs against 48 µs. No legal price is
rejected for being far away.

The costs are these. A far price takes a map search, and a new far price a map
node. A window move costs per level, as described above, and the worst case,
about 3 ms, is too slow for a latency-sensitive caller to ignore; it needs
one side's half of the window full and a market that jumps past it.
A level outside the window is slower to sweep than one inside it: in the
benchmark's sweep of 64 levels, where half of the levels are outside, it takes
1,986 ns against 1,083 ns. And the hot paths do a little more work to tell the
window from the outside: `addOrder` is +6% and a
`modifyOrder` that changes the price +13%. These are
accepted, in exchange for the memory and for no longer rejecting prices.

**An intrusive queue within a level.** The requirement is FIFO with O(1)
removal from the middle — a cancel must not walk the level. A doubly linked
list gives exactly that, and linking the nodes through the orders themselves
means it costs no allocation. A `std::vector` would traverse faster but make
mid-level removal O(n). The cost is that the list is written by hand and
trusts its caller: unlinking a node that is not in the queue silently
corrupts it. A node's links are cleared when it leaves a queue and checked
by `assert` when it joins one, and the queue has its own tests, but the book
is what keeps the rule.

**A pool and raw pointers, not `std::shared_ptr<Order>`.** Each order used to
be referenced from its level list and from `orders_`, which looked like shared
ownership but was not: the book owned the order from the moment it rested
until it was filled or cancelled. Plain pointers into a pool say that
directly and remove the atomic reference counting from the hot path. The
price is the lifetime rule described above, which is why the pool poisons its
free slots under AddressSanitizer. The pool grows in chunks and never
shrinks, so after a peak it keeps its slots until the book is destroyed. A
fixed capacity, as many production engines use, would remove even the
chunk allocations, but it would give `addOrder` a way to fail ("book full")
that the API does not have.

**A paged table, not a hash map or one flat array.** A hash map works for any
key, and pays for it on every operation: a hash, a search through a bucket and
a node allocated per order. Sequential IDs need none of that. One flat array
indexed by ID would be simpler still, but it keeps 8 bytes for every order
ever placed, and growing it copies everything. Pages keep the direct lookup
and give their memory back for reuse once every order in them is gone. The
price is that one old order keeps its whole page, 32 KB, in use. The list of
pages itself only grows, by 16 bytes for every 4096 IDs, which is about 4 MB
after a billion orders. And like the pool, the table keeps the pages it has
until the book is destroyed.

**One cache line per order.** An `OrderNode` is the 32-byte order, two links
and two level pointers: 64 bytes. The `orders_` entry is one pointer. Keeping
the two level pointers in the node and not in that entry costs nothing at
cancel time, which reads the node anyway.

**Allocations per resting order.** None, normally: the order and its place in
the queue come from the pool, and its lookup entry from the order table, which
both allocate only when they need another chunk or page. A new price level
inside the window allocates nothing either. A new price outside it takes a map
node from the node pool, which asks the system for memory only when it has no
free block, and so does a window move, once for each level that leaves. An
order that trades still allocates the `trades` vector in its `OrderResult`.

---

## Building

Requires CMake ≥ 3.25 and a C++20 compiler. GoogleTest (v1.14.0) is fetched
automatically with `FetchContent` on first configure. It is only fetched when
building this repository itself, not when it is used as a dependency. The
benchmark tools also need zlib, to read the ITCH files.

```bash
cmake -DCMAKE_BUILD_TYPE=Release -S . -B build
cmake --build build --parallel
```

### Tests

```bash
ctest --test-dir build --output-on-failure
# or directly, for GoogleTest's own output / filters:
./build/tests/orderbook_tests
```

### Using it from another CMake project

Pull the repository in with `FetchContent` (or `add_subdirectory` on a local
copy) and link `orderbook_lib`:

```cmake
include(FetchContent)

FetchContent_Declare(
    orderbook
    GIT_REPOSITORY https://github.com/wmarcos15/OrderBook.git
    GIT_TAG v2.3.1
)

FetchContent_MakeAvailable(orderbook)

target_link_libraries(my_target PRIVATE orderbook_lib)
```

That gives `my_target` the include path for `orderbook.hpp` and compiles it
as C++20, which the library requires. Nothing else comes along: the tests,
the benchmarks, the example executable and the GoogleTest download are only
set up when OrderBook is the top-level project, so they
do not appear in your build or in your `ctest` run.

---

## Benchmarks

The benchmarks answer one question: is a version of the engine faster or slower than another one, and by how much. They compare releases and patches with each other. They do not produce one number to quote.

### Method

There are two kinds of input.

- **Replay of real days.** A converter turns a day of Nasdaq ITCH or Coinbase order messages into a replay file: every add, cancel, modify and market order, in the order the engine would see them. A first part builds the book the day starts with, and the timed part plays the rest of the day. The driver plays the file again and checks that every library gives the same IDs, the same fills and the same book at regular checkpoints.
- **Single-question scenarios.** Each scenario times one operation on a book that is built for it: `add_join`, `cancel_tail`, `ioc_best`, `sweep_window_16`, `window_move_56` and so on. A scenario runs on a background book, and the background comes from the generator.

The **generator** (`orderbook_gen`) writes synthetic order flow from tables counted on real ITCH days. It is used for the scenario backgrounds and for long streams where the price drifts at a chosen speed. Generated inputs are always labelled as generated.

Each version of the engine is built as **one library per git tag** (`v1.0.0`, `v2.0.0`, ..., `main`). The driver, `orderbook_bench`, loads a library with `dlopen` and calls it through a small C interface, so every version runs the same loop. **One process runs one library on one input.** Nothing else runs at the same time.

The processes of a session run in **alternating order**. In each round every library runs once, in a shuffled order, and the next round runs them in the reverse order. Slow drift in the machine then hits both sides of a comparison the same way. A round gives one ratio for each pair of libraries, and the 12 rounds of a normal session give 12 ratios.

Every ratio gets a **95% interval** (a sign test on the rounds, no assumption about the shape of the noise), and the verdict follows the **1% rule**:

- *slower* if the whole interval is above 1.01,
- *faster* if the whole interval is below 0.99,
- *run more* if the interval contains 1.01 or 0.99,
- *equal within noise* otherwise.

A difference smaller than 1% is not reported as a change, because this machine cannot tell it from noise.

Each input is measured in three passes, plus a check pass before them.

1. **Speed.** Time per operation over samples of 1,000,000 operations, from a replay or a scenario. Median per process.
2. **Latency.** The time of single operations, kept per kind (add, cancel, modify, market order) with percentiles up to p99.99 and a list of the slowest 0.1%.
3. **Labels.** The same input on a build of the engine that counts what it does (window moves, levels created in the maps, pool and table growth, allocations). The label tells which operations were slow and why.

The check pass runs first and fails the session early if a library disagrees with the others. A memory run (peak footprint) goes with the passes.

**Quiet-machine checklist.** The noise of the machine matters more than anything in the code. Before a session:

- plug in the AC power,
- switch Low Power Mode off,
- close the menu-bar apps and everything else that is open,
- leave nothing printing to the terminal. Streaming text raises the interruptions on every performance core. The runner writes to a log file and prints one line at the end.

`run_session.py` refuses to start on battery or in Low Power Mode. `--force` overrides that.

### Running the benchmarks

Benchmarks only mean something in a **Release** build. From the repository root:

```bash
# 1. The tools: driver, converters, generator, tests
cmake -DCMAKE_BUILD_TYPE=Release -S . -B build
cmake --build build --parallel

# 2. One library per version, into build-bench/libs
benchmarks/build_libs.sh v1.0.0 v2.0.0 v2.1.0 v2.2.0 v2.2.1 v2.3.0 v2.3.1 main=. main-labels=.:labels

# 3. The replay inputs, into bench-inputs (asks before it builds)
benchmarks/make_inputs.sh data bench-inputs

# 4. A session, from a plan
python3 benchmarks/run_session.py benchmarks/plans/full.json

# 5. The report
python3 benchmarks/report.py bench-data/<session>
```

`build_libs.sh` takes `NAME=REV` (a git revision, or `.` for the working tree). A bare tag stands for `tag=tag`. `:labels` builds the counting variant, and `+PATCH.diff` applies a patch to the revision.

`run_session.py --dry-run` prints the run list and runs nothing. The terminal stays silent during a session: progress goes to `progress.log` in the session folder. Seven plans are in `benchmarks/plans/`:

| Plan | What it is for |
|---|---|
| `smoke.json` | A few minutes. Two libraries, two rounds. Checks that everything works. |
| `quick.json` | About 12 minutes. `main` against v2.3.1, check and speed only, 6 rounds, 2 samples a scenario. A first answer after a change; when the verdict is *run more*, use `full.json`. |
| `full.json` | Every release and `main`, on every input. |
| `noise.json` | `main` against itself. Shows how much noise the machine has. |
| `window.json` | `main` with window sizes 16,384, 32,768 and 65,536. |
| `patches.json` | `main` against the patches under test. |
| `releases.json` | About 45 minutes. Every release from v1.0.0 to v2.3.1 on the NVDA, QQQ, BTC and generated days and both scenario books, check and speed only. v2.2.0 and v2.2.1 skip the real days: their price array is smaller than those days' bands. |

An input's `samples` sets the samples of its speed runs (the driver's `--samples`); it is what shortens a scenario run, which ignores `ops_per_sample`. Run with `--build` so both libraries have the current harness.

The session folder is `bench-data/<date-time>/`. Both `bench-data/` and `bench-inputs/` are ignored by git.

`report.py` writes into `report/` inside the first session folder: `verdicts.md`, `health.md`, a causes table per input, and the plots. It needs matplotlib for the plots only (`pip install -r benchmarks/requirements.txt`). `--aa` adds a false-positive check to `health.md`, and `--summary FILE --label LABEL` writes the small summary file that is committed per release.

The summaries are committed in `benchmarks/results/`, one per release or comparison. `plot.py SUMMARY --out DIR` draws the charts for the documentation from one of them: `releases.png`, the time per order on each day for every library, and `operations.png`, single operations with `--base` against `--new` (by default v2.0.0 against the last library). The current ones come from `releases-2026-12-02.json`:

```bash
python3 benchmarks/plot.py benchmarks/results/releases-2026-12-02.json --out benchmarks/results
```

The Python tests run with `cd benchmarks && python3 -I -m unittest discover -s . -p '*_test.py'` (and the same with `-s calibrate`). On Linux, `benchmarks/linux_check.sh` builds and runs everything inside the `gcc:15` Docker image, on generated inputs only.

### Inputs

The real data comes from two places.

- **Nasdaq ITCH.** Full-day files for 2020-01-30, 2021-07-13 and 2025-12-08. `fetch_itch.sh` downloads one file, in 8 parts.
- **Coinbase, through Tardis.** BTC-USD on 2026-11-01, 2026-06-01 and 2025-12-01. Tardis serves the first day of each month for free. `fetch_tardis.sh` downloads one day, one minute per request (1,440 requests).

Both scripts print what they will fetch (the URL, the size, the destination) and **ask before they download anything**. `--yes` skips the question. They resume where they stopped.

```bash
benchmarks/fetch_itch.sh S120825-v50.txt.gz data/itch-2025-12-08
benchmarks/fetch_tardis.sh BTC-USD 2026-11-01 data/coinbase-btc-2026-11-01
```

`make_inputs.sh DATA_DIR OUT_DIR` turns them into replay files. It lists every conversion with its rough size, asks, runs them one at a time, and skips files that exist. The inputs are:

| Input | Source | Size |
|---|---|---|
| `itch-2025-nvda`, `itch-{2020,2021,2025}-qqq` | one stock for the whole day | 0.1 to 0.2 GB each |
| `itch-2025-median` | the stock with the median message count | under 0.05 GB |
| `itch-2025-top500` | the 500 busiest stocks, many books at once | up to 10 GB |
| `cb-{2026-11-01,2026-06-01,2025-12-01}-btc` | one day of BTC-USD | 0.5 to 1 GB each |
| `gen-{typical,large}-drift{0,1k,10k,100k}` | the generator, 10 M messages | about 0.25 GB each |
| `bg-typical`, `bg-large` | the scenario backgrounds | under 0.01 GB |

The converters also write a small JSON file next to each replay file. It holds the source file's hash, the counts, and statistics of the order flow (how far from the best price orders arrive and leave, how long the queues are, how fast the best price moves). The generator is tuned against the same statistics.

**Clipped copies.** For every real stream `make_inputs.sh` builds the full file and a `-clip` copy. Real days can have orders far from the market, and a version before v2.3.0 keeps one level for every price between the lowest and the highest. A stub quote at a tiny price makes a band of about 20 million ticks, and those versions skip the file. The clipped copy keeps a band of 1,000,000 ticks around the middle of the day's best prices (`--clip-band 1000000`) and drops every order outside it, with its later messages. The sidecar counts what was dropped. The plans run every library on the clipped copies, and only the libraries whose band fits on the full ones.

---

## Project structure

```
OrderBook/
├── .github/workflows/ci.yml    # on every push and pull request: build + tests on Ubuntu and macOS, sanitizers on Ubuntu
├── LICENSE
├── CMakeLists.txt              # tests, benchmarks and GoogleTest only as the top-level project
├── src/
│   ├── CMakeLists.txt          # orderbook_lib + `orderbook` example executable
│   ├── main.cpp                # the Usage example above, runnable
│   └── lib/
│       ├── types.hpp           # Price, Quantity, OrderID, Side, OrderType, SelfTradePolicy, OrderStatus
│       ├── order.hpp
│       ├── orderbook.hpp / .cpp
│       ├── pool.hpp            # detail::Pool: chunked slot pool with ASan poisoning (header only)
│       ├── order_queue.hpp     # detail::OrderNode, OrderQueue, LevelData, Level: the intrusive level queue (header only)
│       ├── order_table.hpp     # detail::OrderTable: finds an order by its ID, in pages (header only)
│       ├── bitmap.hpp          # detail::Bitmap: one bit per position, with a summary to skip gaps (header only)
│       ├── side_index.hpp      # detail::SideIndex: which positions one side uses, and its best (header only)
│       ├── window.hpp          # detail::Window: the ring of levels around the market, with the side indexes (header only)
│       ├── price_levels.hpp    # detail::PriceLevels: the window plus the two maps, and the window moves (header only)
│       ├── node_pool.hpp       # detail::NodePool: the maps' nodes, in chunks that never move (header only)
│       ├── bench_counters.hpp  # counters for the benchmark label build; nothing unless ORDERBOOK_BENCH_COUNTERS is set (header only)
│       └── trade.hpp / .cpp    # Trade, OrderResult, printTrade(s)
├── tests/
│   ├── CMakeLists.txt          # orderbook_tests, registered with ctest
│   ├── test_utils.hpp          # shared owners, fixtures that run each test for both sides
│   ├── queue_test_utils.hpp    # shared nodes and walks over a queue
│   ├── reference_book.hpp      # the rules written the plain way, to compare the book with
│   ├── book_config_test.cpp    # configuration, and the prices it allows
│   ├── add_order_test.cpp      # resting, level data, rejected orders, many orders
│   ├── cancel_order_test.cpp   # cancel, and the best price after it
│   ├── modify_order_test.cpp   # modify: in place, with a new ID, across the spread
│   ├── matching_test.cpp       # GTC and IOC: fills, sweeps, time priority, owners
│   ├── fill_or_kill_test.cpp   # FOK
│   ├── market_order_test.cpp   # market orders
│   ├── self_trade_test.cpp     # self-trade prevention
│   ├── depth_test.cpp          # depth snapshot
│   ├── price_band_test.cpp     # edges, ticks, illegal prices, the next best price, levels that change side
│   ├── price_window_test.cpp   # far prices: levels in the maps, sweeps and depth across the window, band edges
│   ├── moved_book_test.cpp     # a book that has been moved
│   ├── allocation_test.cpp     # running out of memory, and calls that allocate nothing
│   ├── random_test.cpp         # random runs against the reference book
│   ├── pool_test.cpp           # the pool: reuse order, growth, address stability, move
│   ├── order_queue_test.cpp    # the queue: push, pop, unlink at every position, relinking
│   ├── order_table_test.cpp    # the table: lookup, page edges, page reuse, growth, move
│   ├── bitmap_test.cpp         # the bitmap: search both ways, word and summary edges
│   ├── side_index_test.cpp     # one side: best, next worse, move
│   ├── window_test.cpp         # the window: prices and positions, slots, totals, both sides, shifts
│   ├── price_levels_test.cpp   # the window and the maps: routing, best and next over the chain, moves
│   ├── node_pool_test.cpp      # the node pool: chunk growth, reuse, failed allocations
│   └── bench_counters_test.cpp # the benchmark counters: off by default, counting when on
└── benchmarks/
    ├── CMakeLists.txt          # adds every part below that has a CMakeLists.txt
    ├── harness/                # shared: the C interface to a library, the replay file format, timer and counters, random numbers
    ├── lib/                    # the code compiled once per version into a library: adapter, replay loops, scenarios
    ├── driver/                 # orderbook_bench: loads a library, runs a replay or a scenario, writes the results
    ├── convert/                # orderbook_itch2rpl: ITCH to replay, plus the gzip reader, sha256, the FIFO model and the flow statistics
    ├── coinbase/               # orderbook_cb2rpl: Tardis Coinbase to replay
    ├── gen/                    # orderbook_gen: synthetic order flow from the calibration tables
    ├── calibrate/              # make_tables.py: calibration tables from the ITCH flow statistics
    ├── calibration/            # the committed tables, one per ITCH day
    ├── profile/
    │   ├── driver.cpp          # orderbook_profile: one operation or a replay in a loop, for a profiler
    │   └── breakdown.py        # samples it and prints where the time goes (macOS)
    ├── plans/                  # smoke, quick, full, noise, window, patches and releases: what a session runs
    ├── results/                # the committed summaries and the charts drawn from them
    ├── build_libs.sh           # one library per git revision
    ├── run_session.py          # runs a plan into bench-data/<date-time>/
    ├── report.py               # a session folder into verdicts, health notes, cause tables and plots
    ├── plot.py                 # a committed summary into the charts for the documentation
    ├── make_inputs.sh          # replay inputs from the downloaded data and the generator
    ├── fetch_itch.sh           # downloads one ITCH file (asks first)
    ├── fetch_tardis.sh         # downloads one Coinbase day from Tardis (asks first)
    ├── linux_check.sh          # builds and runs the benchmarks inside the gcc:15 image
    ├── requirements.txt        # matplotlib, for report.py and plot.py
    └── old/                    # the Google Benchmark results and their README
```

---

## Future work

- **A faster tree outside the window.** The two maps are `std::map`s, and a
  window move pays for each level that crosses
  ([issue #38](https://github.com/wmarcos15/OrderBook/issues/38)).
- **Negative prices.** Zero and below are illegal, because the window works on
  positive ticks
  ([issue #39](https://github.com/wmarcos15/OrderBook/issues/39)).
