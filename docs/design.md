# Design

[Home](../README.md) · [Guide](guide.md) · [Market feed](market-feed.md) · **Design** · [Benchmarks](benchmarks.md) · [Changelog](../CHANGELOG.md)

How the book is built inside, and why. It is written for someone who has never opened the code: each section starts
from the problem, then shows the structure that solves it, with a diagram of a real state of the book.

Three goals shaped it. Finding where a price lives is arithmetic, not a search, for every price near the market.
Adding and removing orders allocates almost nothing once the book has warmed up. And the common operations follow a
few pointers instead of walking lists or trees. The book is single-threaded and has no locks: one call runs from start
to end before the next one begins.

## The whole book

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/whole-book-dark.svg">
  <img alt="The order table, the pool and the price levels, with the window drawn as a ring of levels, and the pointers between them" src="images/whole-book-light.svg">
</picture>

Three structures hold the book, and the diagram shows how they point at each other.

- The **order table** (blue) finds an order by its ID. Its pages hold, for each ID, the address of the order's node.
- The **pool** (green) holds the nodes. A node is one resting order plus its links: `next` and `prev` to the orders
  after and before it at the same price, and `level` to its price level. Free nodes wait in a chain for the next
  order.
- The **price levels** (orange) hold one level for each price with orders: the queue of its orders, from `head`, the
  oldest, to `tail`, the newest, with their total quantity and how many there are. Levels near the market live in
  the window, a ring that [Prices: the window](#prices-the-window) explains. The rest live in maps outside it. The
  bid index, and its twin for the asks, knows where the best price is.

The pointers are what keep the operations short. A cancel goes from the ID to the node through the table, from the
node to its level through `level`, and out of the queue through `prev` and `next`, without ever searching by price.
A match starts at the best level, which the index already knows, and takes orders from its `head`. Every arrow in the
diagram is one pointer, followed in one step.

In the diagram, three buys rest at 10,000: orders 12,301, 12,302 and 12,303. Their IDs fall in page 3 of the table,
page 1 has already been given up, and the levels around 10,000 are empty.

## Storing orders

A resting order lives in a **node**: the order itself plus three pointers, to the order before it and after it at
the same price and to its level. A node takes at most 64 bytes, one cache line. Three structures handle nodes: the
**pool** hands them out, the **queue** at each level keeps them in time order, and the **order table** finds them by
ID. [The whole book](#the-whole-book) shows them at one moment. The two diagrams here show what changes as orders
come and go.

### The pool

Asking the system allocator for memory on every order is slow and unpredictable, and it scatters the orders around
memory. So the pool takes memory in **chunks** of 4,096 slots, each big enough for one node. A chunk never moves and
is only freed with the book, so a node stays at the same address for as long as its order rests. That is what lets
the order table and the levels point straight at nodes.

The free slots form a chain: each free slot holds the address of the next free one, in the memory the node would
use, and `free_` points at the first. Taking a slot means taking the first one and moving `free_` to the next.
Giving one back means making it the new first. Both are a couple of pointer writes. A new chunk is made only when the
chain is empty, so once the book has warmed up, the pool allocates nothing for new orders. The slot given back last is
the next one handed out, and since it was used a moment ago it is likely still in the cache.

### The queue at each level

Orders at the same price trade oldest first. Each level keeps its orders in a queue, from `head`, the oldest, to
`tail`, the newest. The links live in the nodes themselves: each one points at the order before it (`prev`) and after
it (`next`). A new order joins at the tail, and a fill takes the head. A cancel can take a node from anywhere: it
already knows its neighbours, so it links them to each other without walking the queue. All three take the same
time however long the queue is.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/node-life-dark.svg">
  <img alt="Three moments of the pool's free chain and a level's queue: order 12,303 takes slot 3 from the front of the chain and joins the back of the queue, then order 12,301 fills and its slot 1 goes back to the front of the chain" src="images/node-life-light.svg">
</picture>

In the diagram, slots 3 and 4 are free and orders 12,301 and 12,302 wait at 10,000. Order 12,303 arrives and rests:
it takes slot 3, the front of the chain, and joins the back of the queue. Then 12,301, the oldest, is filled: it
leaves the front of the queue, and slot 1 goes back to the front of the chain, ready for the next order.

### The order table

Cancelling or modifying an order names it by its ID, so the book has to find a node from an ID. A hash map would
work, but the book hands out the IDs itself, counting up from 1, and that allows something simpler. The IDs are split
into **pages** of 4,096: `ID / 4096` is the page and `ID % 4096` is the slot in it, and the slot holds the address of
the node. ID 12,301 is page 3, slot 13. Finding an order is two array reads, with no hashing. A **directory** lists
the pages in order.

The catch is old pages. Most orders leave soon after they arrive, filled or cancelled, but a few rest much longer. A
page kept alive by a handful of old orders would hold 32 KB (4,096 pointers) for almost nothing. So when a page that
is not the newest drops to 32 orders or fewer, they move to the **overflow**, a small hash map, and the page is given
up. Up to four given-up pages are kept as **spares**, so a new page can reuse one without allocating; any more go back
to the system. The newest page is given up only if it empties, because new IDs still land in it.

Giving a page up means finding its last orders, and they can be in any of its 4,096 slots. The book reads the slots 8
at a time and skips a group when all 8 are empty, which most are. It is still the longest thing a cancel can do, and
the order that takes the page down to 32 pays for it.

To find an ID, the book looks at its page, and if the page is gone, at the overflow. The directory drops the empty
entries at its front too, when it has to grow and they are about half of it or more (half, rounded down), so it follows
the pages in use instead of growing forever.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/page-life-dark.svg">
  <img alt="Three moments of the order table: page 1 drops to 32 orders, which move to the overflow while the page becomes a spare; then order 16,384 opens page 4, which takes the spare, and the empty entry for page 1 is dropped" src="images/page-life-light.svg">
</picture>

In the diagram, page 3 is the newest and page 1 still has 34 orders. Two of them leave, so 32 are left: they move to
the overflow, which goes from 5 to 37 orders, and page 1's memory becomes a second spare. Later order 16,384 arrives,
the first ID of page 4. Page 4 takes a spare, and the directory drops the empty entry for page 1, so it now starts at
page 2.

Room in the overflow is made when orders are added, before anything changes. Removing an order never allocates, so
it cannot fail halfway.

## Prices: the window

Every price with resting orders has a **level**: the queue of its orders, oldest first, with their total quantity
and count. Matching, adding and cancelling all start by finding a level, so this has to be fast. A map from price to
level would search a tree every time. The book uses an array instead, so finding a level is arithmetic.

An array cannot hold every possible price, since prices go up to two billion. It holds a stretch of them around the
market, the **window**: 65,536 prices by default (about 2 MB), or fewer if the band of legal prices is narrower.
Almost every order lands inside it. The few that land far from the market go to two ordinary maps, one per side.

The diagrams use a window of 8 prices and a tick size of 1, so a price and its tick are the same number. A **tick**
is a price divided by the tick size: with a tick size of 5, the price 50,000 is tick 10,000.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/window-slots-dark.svg">
  <img alt="A window of 8 prices from 9,996 to 10,003, each with its position, its slot and its bits in the bid and ask bitmaps, between the bids map and the asks map" src="images/window-slots-light.svg">
</picture>

### Position and slot

The window starts at a tick called `base_`, 9,996 in the diagram, and every price in it has two numbers.

Its **position** is where it is in the window, counting up from the bottom: `tick - base_`. 9,996 is position 0 and
10,003 is position 7. Positions follow the prices, so they are what the book uses to walk the prices in order. They
change whenever the window moves.

Its **slot** is where its level actually lives in the array: `tick % size`. 10,000 is slot 0, because 10,000 is a
multiple of 8, and 9,996 is slot 4. The slot depends on the price alone, never on where the window is, so a price
keeps the same slot for the life of the book. The size is always a power of two, so the remainder is a single bit
mask, `tick & (size - 1)`, and no division is needed.

The obvious choice would be to store each level at its position. But every time the window moved, every level would
then have to shift along the array to its new position. With slots, a level never moves while its price stays in the
window. Positions are just a way of reading the same array in price order.

### A ring buffer

Read along the slot row of the diagram, from the lowest price to the highest: 4, 5, 6, 7, 0, 1, 2, 3. The window
starts in the middle of the array, runs to the end and carries on from the start. That makes it a **ring buffer**, an
array read as if its end joined back onto its start. [The whole book](#the-whole-book) draws it that way.

In a textbook ring buffer, a start index marks where the data begins, and item `i` lives at `(start + i) % size`.
Here the start is `base_` and item `i` is position `i`, so the level at position `i` lives at
`(base_ + i) % size`, which is just the price's tick modulo the size. When the start moves forward, the entries that
drop off the front become free and are reused at the back, and nothing in between is copied.

It differs from the usual queue in two ways. Items are not pushed one by one at the back: they are found by price,
anywhere in the window. And the start can jump many prices at once. Each slot is shared by prices that are a window
apart, such as 9,996 and 10,004 in slot 4, but only one of them can be inside the window at a time, so they never
clash.

### The best price

A price never has buys and sells resting at once, since they would have traded. So one array of levels serves both
sides, and two bitmaps say which side each position belongs to, one bit per position: `bids_` and `asks_`.

The best bid is the highest bit set in `bids_`, and the best ask the lowest bit set in `asks_`. The book also keeps
the best of each side as a plain number, so reading it costs nothing. It only searches the bitmap to go from one level
to the next, such as when the best level empties. To make that search quick across 65,536 bits, each bitmap keeps a
summary with one bit per 64-bit word, set when the word has any bit set, so long empty stretches are skipped instead of
read.

### Outside the window

Prices outside the window go to two maps, `outside_->bids` and `outside_->asks`. Bids outside are always below the
window and asks always above it, which is the natural shape of a book: buyers below the market, sellers above. So to
walk one side in price order, the book walks the window first and then that side's map, which is already sorted.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/window-move-dark.svg">
  <img alt="The window moving from 9,996 to 10,000: the bids at 9,997 and 9,998 go to the bids map, the ask at 10,006 comes in, and 10,000 to 10,003 keep their slots" src="images/window-move-light.svg">
</picture>

### When the window moves, and why

Markets drift. If the market drifted out of the window, every new order would land in the maps, where each new price
costs a tree search and a new map entry. So the window follows the market.

Moving has a cost, though, so the window does not move on every order. It moves only when all of these hold:

1. **An order rests.** It did not fully trade, and part of it joins the book.
2. **It rests at the top of its side**: at or better than the best price on that side, or on an empty side. An order
   behind the best does not change where the market is. If it is far away, it simply goes to the map.
3. **Its price is near an edge**: outside the window, or in its outer eighth at either end, 8,192 prices for the
   default window. The margin means the market can drift for a while before the next move.

When it moves, the window centres on the middle of the market: halfway between the new price and the best price on
the other side, never leaving the band of legal prices. That leaves room on both sides of the market.

In the diagram, a buy rests at 10,003. It is the new best bid, and it sits at position 7, the top edge. The best ask
is 10,006, so the middle is 10,004, and the window has to start 4 below it: the new `base_` is 10,000. The move takes
three steps:

1. **Levels leave.** The levels with orders that fall below the new window, 9,997 and 9,998, move to the bids map.
2. **The start moves.** `base_` becomes 10,000. Every position is now 4 lower, so both bitmaps drop their first 4
   bits.
3. **Levels come in.** Levels in the maps that now fit move into the window. The ask at 10,006 takes slot 6, the
   slot 9,998 has just left.

Then the buy rests at 10,003, in slot 3.

10,000 to 10,003 are in the window before and after, and their slots come from their prices, so they stay exactly
where they were. A move costs a walk over the levels in the window to see which ones leave, the levels that leave or
come in, each with its orders pointed at the new place, and shifting the two bitmaps: 1,024 words each for the default
window.

Room in the maps for the levels that leave is made before anything moves. If memory runs out, the move throws and
the book is as it was.

## The path of an order

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="images/order-path-dark.svg">
  <img alt="The steps of an add and of a cancel, and the structures each one touches" src="images/order-path-light.svg">
</picture>

Every call goes through a few steps, and each step can end it early with a result that says why. The diagram shows
the steps of an add and of a cancel, the structures each step touches and the result each ending returns.

**Adding an order**

1. **Check.** A price off the tick or outside the band, or a quantity of zero, is rejected before anything changes.
   A rejected add uses no ID.
2. **Fill or kill.** A `FOK` order trades in full or not at all, so before trading anything the book walks the
   orders it would meet, best price first. If they are not enough, the order is cancelled with `fillOrKill` and
   nothing has traded. It walks single orders, not level totals, because an order of the same owner either stops
   it, and then the reason is `selfTrade`, or does not count, depending on the
   [self-trade policy](guide.md#self-trade-prevention).
3. **Match.** While the order has quantity left and the best price on the other side is within its limit, it trades
   with the oldest order at that price, the level's `head`. A resting order that is filled leaves its queue, the
   pool and the table. When a level empties, the index finds the next best price. If the head belongs to the same
   owner, the self-trade policy decides: `cancelNewest` cancels the incoming order with `selfTrade`, and
   `cancelOldest` cancels the resting one and goes on matching.
4. **Immediate or cancel.** An `IOC` order, or a market order, never rests: whatever is left is cancelled with
   `unfilled`.
5. **Rest.** What is left joins the book. The window moves first if it has to, then the order takes a node from the
   pool and a slot in the table, and joins the back of its level's queue.

The state then says how it went: `newOrder` if nothing traded, `partiallyFilled` if some of it traded and the rest
rests, `filled` if all of it traded. Most orders cross nothing, and matching answers that with one comparison. An
order that never rests takes no node and no slot in the table.

**Cancelling an order**

1. **Find.** The table gives the node for the ID. An ID that is not resting is rejected with `unknownOrder`.
2. **Unlink.** The node leaves its level's queue through its `prev` and `next`. If the level is now empty, its bit
   in the index is cleared, or, outside the window, it leaves its map.
3. **Free.** The ID leaves the table, which may give up its page, and the node goes back to the front of the pool's
   free chain.

The result is `cancelled` with the reason given, `requested` by default.

A modify is one of the two. Lowering the quantity at the same price shrinks the order where it is and keeps its place
in the queue. Any other change cancels it and adds a new order with a new ID, which matches first, as on an exchange;
`replacedOrderID` names the old one. With the [market feed](market-feed.md) on, every step that changes a resting
order also announces it.

## Complexity

Costs are per call. *k* is the number of orders an add trades with, *m* the number of levels in one side's map
outside the window, and *d* the number of levels or orders a getter returns.

| Operation | Cost | Why |
|---|---|---|
| Add that rests, inside the window | O(1) | Arithmetic finds the level; the pool and the table give a node and a slot |
| Add that rests, outside the window | O(log *m*) | A search in that side's map |
| Matching | O(1) per trade, O(*k*) in all | Each trade takes the head of the best level; O(log *m*) more for each level it empties outside the window |
| Fill or kill check | O(orders walked) | It walks single orders until it has found enough |
| Cancel | O(1) | The table, then `prev` and `next`; O(log *m*) if it empties a level outside the window |
| Modify, lower quantity at the same price | O(1) | The order shrinks where it is |
| Modify, anything else | A cancel and an add | |
| Best bid or ask | O(1) | Kept as a number |
| Quantity or count at a price | O(1), O(log *m*) outside the window | |
| Order by ID | O(1) | The table |
| Depth of *d* levels | O(*d*) | The bitmaps skip empty prices; O(log *m*) for each level outside the window |
| Snapshot | O(resting orders) | Every order, in queue order; O(log *m*) more for each level outside the window |
| Creating a book | O(`windowSize`) | The window is allocated and zeroed |

Lookups in the overflow are hash lookups, O(1) on average. A few steps are rare and bigger, and the table leaves them
out:

- The pool makes a new chunk when its free chain is empty, and the table opens a page every 4,096 IDs.
- When an old page of the table is given up, up to 4,096 slots are read, 8 at a time, and up to 32 orders move to the
  overflow. It happens at most once per page, to whichever cancel, fill or modify takes the page down to 32 orders, or
  to the add that opens the next page.
- A window move walks the levels in the window, moves the ones that leave or come in, and shifts both bitmaps: 1,024
  words each for the default window.
- When the best level empties, the next best is found in the bitmap. Its summary skips 64 empty words at a time,
  4,096 prices, so even a long gap is crossed in a few reads.

## Memory

What the book holds, piece by piece:

| Piece | Size | Held |
|---|---|---|
| Node | 64 bytes per resting order | In chunks of 4,096 (256 KB). The pool keeps its chunks, so it holds as many nodes as were ever resting at once |
| Order table page | 32 KB, 8 bytes per ID | One for every 4,096 IDs with more than 32 orders still resting, the newest one, and up to 4 spares |
| Overflow | 16 bytes per entry, at least half of it empty | Orders left over from pages that were given up |
| Window | 32 bytes per price, plus 2 bits for the bitmaps | From the moment the book is created: about 2 MB for the default 65,536 prices |
| Maps outside the window | One map node per level | Only for prices outside the window |
| Feed buffer | One message per change | Until the reader clears it |

The window is the only fixed cost. A single book with many traders, such as a market simulator, pays it once. A
program with many books that hold few orders each can make it smaller with `windowSize`.

The rest follows the orders. The pool grows to the most orders that rested at once and keeps that memory for the next
ones. The table follows the orders still resting, not the IDs handed out: a page is given up once few of its orders
are left, so a long day does not leave a trail of old pages behind.

What a whole trading day takes is measured on the [Benchmarks](benchmarks.md#results) page.

## Trade-offs

**The size of the window.** A bigger window keeps more prices on the fast path, but every price costs 32 bytes up
front, and creating the book takes longer because the window is zeroed. The default is 65,536 prices, about 2 MB;
`windowSize` changes it, to any power of two up to 2^24. Prices outside the window still work, through a map, at the
cost of a tree search per call and a new map node per new price. A faster structure there is future work
([#38](https://github.com/wmarcos15/OrderBook/issues/38)).

**64-bit quantities.** A level's total is the sum of every order at that price, and with 32-bit quantities it could
wrap around. With 64 bits it cannot. The cost is size: an order and a trade take 40 bytes, and a level 32 instead of
24, so the default window went from 1.6 MB to 2.1 MB.

**Table memory that follows the resting orders.** Before v3, a page of the order table stayed until its last order
left, and one old order was enough to keep 32 KB. Giving pages up early cut the live memory at the end of a real
trading day to about half. A few slow cancels pay for it: the one that gives a page up reads through it, so the
slowest 1 in 10,000 cancels takes 2.2 to 3.2 times as long as before
([Benchmarks](benchmarks.md#the-slowest-cancels)).

**The feed is a buffer, not a callback.** A callback would run in the middle of a change, with the book half updated,
and could call back into the book from there. With a buffer, the reader runs between calls, when the book is whole.
The cost is that the reader has to clear it: the book never does, so a reader that never clears lets it grow.

**No clock inside the book.** Time priority is arrival order, which the queues already keep, so the book needs no
timestamps. Day orders and other time rules belong to whoever runs the book, who cancels with
`CancelReason::expired`. In return the book is deterministic: the same calls always give the same results, which is
what lets the tests check it against a simple reference book and lets the benchmarks replay a whole day.

**One thread.** The book has no locks, so nothing on the hot path waits or synchronises. Whoever runs it calls it from
one thread at a time; to use more cores, each thread runs its own books.

**The book chooses the IDs.** The order table relies on IDs that only go up, so callers cannot pick their own. A
runner that needs its own IDs keeps a map from them to the book's.

**Fill or kill walks orders.** Level totals cannot answer whether a `FOK` fits, since orders of the same owner may not
count, and keeping totals per owner would slow every add and cancel. So a `FOK` walks the orders it would meet, and
only it pays for the walk.

## Project structure

```
src/
├── main.cpp                  A short example: two owners, a few orders and the trades they make
└── lib/
    ├── orderbook.cpp         The book: add, match, rest, cancel and modify
    ├── trade.cpp             Printing a trade
    └── orderbook/            The public headers
        ├── orderbook.hpp     OrderBook, BookConfig and LevelView
        ├── types.hpp         Prices, quantities, IDs and the enums
        ├── order.hpp         Order
        ├── trade.hpp         Trade, OrderResult and CancelResult
        ├── events.hpp        The market feed's messages and BookSnapshot
        └── detail/           The internals, not part of the API
            ├── pool.hpp            The pool
            ├── order_queue.hpp     Nodes, levels and their queues
            ├── order_table.hpp     The order table
            ├── id_map.hpp          The hash map behind the overflow
            ├── price_levels.hpp    The window and the maps outside it
            ├── window.hpp          The ring of levels
            ├── side_index.hpp      The best price of one side
            ├── bitmap.hpp          A bitmap with its summary
            ├── node_pool.hpp       Memory for the nodes of the maps outside the window
            └── bench_counters.hpp  Counters for benchmark builds, empty in normal ones
tests/                        GoogleTest, one file per area, and a random test against a simple reference book
└── consumer/                 A separate project that links the library the way a user would
benchmarks/                   The benchmark suite, explained on the Benchmarks page
docs/                         These pages, with the diagrams in images/
```

Each section of this page has its files: [Storing orders](#storing-orders) is `pool.hpp`,
`order_queue.hpp`, `order_table.hpp` and `id_map.hpp`, and [Prices: the window](#prices-the-window) is
`price_levels.hpp`, `window.hpp`, `side_index.hpp` and `bitmap.hpp`. [The path of an order](#the-path-of-an-order)
is `orderbook.cpp`.
