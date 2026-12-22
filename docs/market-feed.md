# Market feed

[Home](../README.md) · [Guide](guide.md) · **Market feed** · [Design](design.md) · [Benchmarks](benchmarks.md) · [Changelog](../CHANGELOG.md)

With the feed on, the book announces every change to its resting orders: an order was added, traded, reduced or
cancelled. There is one message per order, as in Nasdaq ITCH, so a reader can keep its own copy of the book from the
messages alone, without walking the book after every call. The feed is off by default.

## Turning it on

The feed is a field of `BookConfig`, set when the book is created and fixed after that:

```cpp
OrderBook book(BookConfig {.feed = true});
```

`getBookConfig().feed` says whether a book has it.

With the feed off, the book makes no messages: `events()` is always empty and the sequence stays 0. Each change to
the book costs one check of the flag. With it on, each change also appends a message to a buffer the book keeps.
What that costs on real trading days is measured on the [Benchmarks](benchmarks.md#results) page.

## Messages

Each message is a `BookEvent`, declared in `orderbook/events.hpp`:

| Field | Meaning |
|---|---|
| `sequence` | The message's number in this book ([Sequence numbers](#sequence-numbers)) |
| `change` | What changed: a `Change`, which is `std::variant<Added, Executed, Reduced, Cancelled>` |

| Change | When |
|---|---|
| `Added` | An order starts resting |
| `Executed` | A resting order traded |
| `Reduced` | A resting order shrank in place |
| `Cancelled` | A resting order left the book without trading what it had left |

`Added`:

| Field | Meaning |
|---|---|
| `orderID` | The order that now rests |
| `quantity` | How much rests. For an order that traded on arrival, what was left after its trades |
| `replacedOrderID` | For the new order of a replace, the old order's ID; 0 otherwise |
| `price`, `side` | Where it rests |
| `owner` | Who placed it |

`Executed`:

| Field | Meaning |
|---|---|
| `restingID` | The resting order that traded |
| `incomingID` | The order that traded with it |
| `quantity` | How much traded |
| `price` | The resting order's price, which is where every trade happens |
| `restingOwner`, `incomingOwner` | The owner on each side |

An `Executed` that takes everything the resting order had left also means the order has left the book; no other
message follows for it. The message has no side: the resting order's side came with its `Added`, and the incoming
order is on the other side.

`Reduced`:

| Field | Meaning |
|---|---|
| `orderID` | The order that shrank. It keeps its ID and its place in the queue |
| `removedQuantity` | How much was taken off, not how much is left |

`Cancelled`:

| Field | Meaning |
|---|---|
| `orderID` | The order that left the book |
| `removedQuantity` | Everything it had left |
| `reason` | The reason given to `cancelOrder` (`requested` unless another was given), `selfTrade` when self-trade prevention removed it, or `replaced` for the old order of a replace |

There are no messages per price level. A level's total is the sum of its orders, so a reader that keeps the orders
can keep the levels too ([below](#keeping-a-copy-of-the-book)).

`Added` and `Executed` carry owners, because the book shows everything it holds to whoever runs it. Removing them
before the messages go out to the market is the runner's job, like the rest of
[what the runner does](guide.md#what-the-book-does-and-what-whoever-runs-it-does).

## What each call announces

Only resting orders are announced. An incoming order appears in the `incomingID` of the trades it makes, and gets an
`Added` only for the part of it that rests. An order that never rests (an `IOC`, a market order, a killed `FOK`, an
order stopped by self-trade prevention) gets no message of its own; its [result](guide.md#what-every-call-returns)
says what happened to it.

| Call | Case | Messages, in order |
|---|---|---|
| `addOrder` with `GTC` | Crosses nothing | `Added` |
| | Trades part, and the rest rests | One `Executed` per resting order it trades with, then `Added` for what is left |
| | Trades all of it | One `Executed` per resting order it trades with |
| `addOrder` with `IOC`, `addMarketOrder` | Trades | One `Executed` per resting order it trades with. Nothing for the remainder |
| | Trades nothing | Nothing |
| `addOrder` with `FOK` | Fills | One `Executed` per resting order it trades with |
| | Killed | Nothing |
| Any add, self-trade with `cancelNewest` | Stopped by its own order | The `Executed` of trades made before the stop, if any. Nothing for the stopped order |
| Any add, self-trade with `cancelOldest` | Reaches its own orders | A `Cancelled` with reason `selfTrade` for each own order it reaches, between the `Executed` messages where it reaches them |
| `cancelOrder` | | `Cancelled` with the reason given, `requested` by default |
| `modifyOrder` | Same price, same quantity | Nothing |
| | Same price, less quantity | `Reduced` |
| | A new price, or more quantity | `Cancelled` with reason `replaced` for the old order, then what the new order does as an add: its `Executed` and self-trade `Cancelled` messages, and `Added` with `replacedOrderID` if it rests |
| Any call | Rejected | Nothing |
| `clearEvents`, `setSelfTradePolicy` and the getters | | Nothing |

Messages come in the order the changes happen: trades in the order they are made, and the `Added` of an incoming
order last.

There is no replace message. The old order leaves with its `Cancelled`, and the new one, which has a new ID and goes
to the back of its queue ([Modifying and cancelling](guide.md#modifying-and-cancelling)), arrives like any incoming
order. Its `Added` carries the old ID, which tells a replace apart from a cancel followed by a new order. If the new
order trades all its quantity, or is stopped by self-trade prevention, there is no `Added`, and the old order is gone
all the same.

An example, with two owners:

```cpp
constexpr OwnerID ALICE = 1;
constexpr OwnerID BOB   = 2;

OrderBook book(BookConfig {.feed = true});

book.addOrder(ALICE, OrderType::GTC, Side::sell, 100, 10);
book.addOrder(ALICE, OrderType::GTC, Side::sell, 101, 10);
book.addOrder(BOB, OrderType::GTC, Side::buy, 101, 35);
book.modifyOrder(3, 102, 15);
```

| `sequence` | `change` |
|---|---|
| 1 | `Added`: order 1, 10 at 100, sell, `ALICE` |
| 2 | `Added`: order 2, 10 at 101, sell, `ALICE` |
| 3 | `Executed`: resting 1, incoming 3, 10 at 100 |
| 4 | `Executed`: resting 2, incoming 3, 10 at 101 |
| 5 | `Added`: order 3, 15 at 101, buy, `BOB` |
| 6 | `Cancelled`: order 3, 15, `replaced` |
| 7 | `Added`: order 4, 15 at 102, buy, `BOB`, replacing 3 |

Orders 1 and 2 have no `Cancelled`: their `Executed` took all they had.

If memory runs out during a call and it throws `std::bad_alloc` ([Guarantees](guide.md#guarantees)), the feed still
matches the book. Trades and self-trade cancels made before the failure stand, and their messages stay. A message for
a change that did not happen, such as the `Added` of an order that could not rest, or the `Cancelled` of a replaced
order that stays in the book, is taken back with its sequence number.

## Reading and clearing

`events()` returns the messages since the last `clearEvents()`, oldest first, as a `std::span<const BookEvent>`. The
span points into the book's buffer, so it is valid until the next call that changes the book, `clearEvents()`
included. Copy what has to outlive it.

`clearEvents()` empties the buffer and leaves the numbering as it is. The book never empties it on its own, so a
reader that never clears lets it grow. The buffer keeps its memory when it is emptied, so a reader that clears
regularly stops allocating once the buffer is as large as the largest batch it reads.

A reader can read after every call, or let several calls pile up and read them all at once. Continuing the example
above, this prints the trades:

```cpp
for (const BookEvent& event : book.events()) {
    const Executed* executed = std::get_if<Executed>(&event.change);
    if (executed == nullptr) continue;

    std::cout << event.sequence << ": " << executed->quantity << " @ " << executed->price << '\n';
}
book.clearEvents();
```

```
3: 10 @ 100
4: 10 @ 101
```

The book never calls the reader back. A callback would run in the middle of a change, with the book half updated, and
could call into the book from there. With a buffer, the reader runs between calls, when the book is whole.

## Sequence numbers

Each book has one counter, and every message takes the next number from it. The first message is 1, and 0 means the
book has announced nothing yet. The numbers have no gaps and are not reset by `clearEvents()`. A call that announces
nothing uses no number. CME's per-instrument sequence works the same way; here one book is one instrument.

The numbers are separate from order IDs: in the example above, order 3 was added by message 5.

Moving a book moves its counter and its unread messages with it, so the moved-to book goes on from the same number.

A reader checks that each message is one above the last it applied. A gap means it missed messages, for example
because they were cleared before it read them, and it has to start again from a snapshot.

## Joining late

A reader that starts after the book, or one that has missed messages, starts from a snapshot. `getSnapshot()` returns
a `BookSnapshot`:

| Field | Meaning |
|---|---|
| `sequence` | The number of the last message announced before it was taken; 0 if none |
| `bids`, `asks` | Every resting order of each side as an `Added`, best price first and in queue order at each price |

Each order shows what it has left at the time of the snapshot, and its `replacedOrderID` is always 0.

The snapshot includes every message up to its sequence, so the reader applies only the messages above it. Messages
still in the buffer when the snapshot was taken are already in it and are skipped. This is the pattern of Nasdaq
GLIMPSE followed by ITCH, or of a CME snapshot followed by the incremental feed:

```cpp
BookSnapshot snapshot = book.getSnapshot();

book.addOrder(BOB, OrderType::GTC, Side::buy, 99, 20);

for (const BookEvent& event : book.events()) {
    // Messages up to the snapshot's sequence are already in it
    if (event.sequence <= snapshot.sequence) continue;

    std::cout << "message " << event.sequence << " follows the snapshot\n";
}
```

`getSnapshot()` walks every resting order, so it costs more as the book grows: take one when a reader joins, not
after every call. It works with the feed off too, as a list of what rests, with sequence 0 and no messages to follow.

The book keeps one buffer and no history. Sending the messages to many readers, keeping them for replay and serving
snapshots to readers that join late is the runner's job.

## Keeping a copy of the book

A reader's copy starts from a snapshot and applies each message after it. This one keeps every resting order by ID:

```cpp
#include "orderbook/orderbook.hpp"

#include <cstdint>
#include <map>
#include <stdexcept>
#include <variant>

using namespace orderbook;

class BookCopy {
private:
    std::uint64_t sequence_;
    std::map<OrderID, Added> orders_;

    void change(const Added& added) {
        // A snapshot does not say what an order replaced
        Added order = added;
        order.replacedOrderID = 0;
        orders_.insert_or_assign(order.orderID, order);
    }

    void change(const Executed& executed) { take(executed.restingID, executed.quantity); }
    void change(const Reduced& reduced) { take(reduced.orderID, reduced.removedQuantity); }
    void change(const Cancelled& cancelled) { take(cancelled.orderID, cancelled.removedQuantity); }

    void take(OrderID id, Quantity quantity) {
        Added& order = orders_.at(id);
        order.quantity -= quantity;

        // Nothing left: the order has left the book
        if (order.quantity == 0) orders_.erase(id);
    }

public:
    explicit BookCopy(const BookSnapshot& snapshot) : sequence_ {snapshot.sequence} {
        for (const Added& order : snapshot.bids) change(order);
        for (const Added& order : snapshot.asks) change(order);
    }

    void apply(const BookEvent& event) {
        // Already in the snapshot
        if (event.sequence <= sequence_) return;
        if (event.sequence != sequence_ + 1) throw std::runtime_error("missed a message");

        sequence_ = event.sequence;
        std::visit([this](const auto& message) { this->change(message); }, event.change);
    }

    bool matches(const BookSnapshot& snapshot) const {
        BookCopy fresh(snapshot);
        return fresh.sequence_ == sequence_ && fresh.orders_ == orders_;
    }
};
```

After each batch, the copy agrees with the book:

```cpp
BookCopy copy(book.getSnapshot());

book.addOrder(ALICE, OrderType::GTC, Side::sell, 103, 5);
book.modifyOrder(4, 102, 10);

for (const BookEvent& event : book.events()) copy.apply(event);
book.clearEvents();

bool same = copy.matches(book.getSnapshot());
```

`matches` compares each order's price, side, owner and quantity. The copy keeps orders by ID, so it does not keep
their order within a price. A copy that needs it keeps a queue per price, with each `Added` at the back: a reduced
order keeps its place, and a replaced one comes back as a new order.

Level totals come from the same messages. An `Added` adds its quantity at its price, and the other three take theirs
off at the price of the order they name, which the copy already holds.

---

Next: [Design](design.md)
