# OrderBook: a C++ limit order book and matching engine

[![CI](https://github.com/wmarcos15/OrderBook/actions/workflows/ci.yml/badge.svg)](https://github.com/wmarcos15/OrderBook/actions/workflows/ci.yml)

**Home** · [Guide](docs/guide.md) · [Market feed](docs/market-feed.md) · [Design](docs/design.md) · [Benchmarks](docs/benchmarks.md) · [Changelog](CHANGELOG.md)

A limit order book and matching engine in C++20, the part of an exchange or a market simulator that holds the orders
and makes the trades. It matches by price-time priority, runs on one thread and is built for low latency.

I measure the engine by replaying real Nasdaq and Coinbase trading days:

| Real trading day, replayed | Time per operation | Memory at the close |
|---|---|---|
| Nasdaq NVDA | 18.2 ns | 43 MB |
| Nasdaq QQQ | 18.5 ns | 31 MB |
| Coinbase BTC | 18.9 ns | 37 MB |

v3.0.0 with the market feed off, on an Apple M2 Max. The time covers the first 5,000,000 operations of each day, and the
memory the whole day. About 24 MB of the memory is the benchmark's own read buffer.
v3.0.0 holds about half the memory of v2.3.1 and takes up to 4% longer per operation, depending on the day.
[Benchmarks](docs/benchmarks.md) has the method and the full results.

![Median time per operation on the NVDA trading day, one bar per engine: v1.0.0 109.4 ns, v2.1.0 67.1 ns, v2.3.1 17.9 ns, v3.0.0 18.2 ns](benchmarks/results/releases.png)

## Where to go

| I want to… | Go to |
|---|---|
| use the book | [Guide](docs/guide.md) |
| follow its changes, like a market data feed | [Market feed](docs/market-feed.md) |
| know how it is fast | [Design](docs/design.md) |
| see the numbers | [Benchmarks](docs/benchmarks.md) |
| upgrade from v2 | [Changelog](CHANGELOG.md) |

## What it does

- `GTC`, `IOC`, `FOK` and market orders, with cancel and modify.
- Every call returns what happened to the order, like an execution report.
- Self-trade prevention, with a policy per owner.
- Any legal price is accepted, however far from the market.
- Depth by level, a snapshot of every order, and an optional market feed like Nasdaq ITCH.
- 1,400+ unit tests, including random runs against a simple reference book.

## Example

```cpp
#include "orderbook/orderbook.hpp"

#include <iostream>

using namespace orderbook;

int main() {
    OrderBook book;

    // Owner 1 sells 50 at 10,001, then owner 2 buys 80 at up to 10,002
    book.addOrder(1, OrderType::GTC, Side::sell, 10'001, 50);
    OrderResult bid = book.addOrder(2, OrderType::GTC, Side::buy, 10'002, 80);

    printTrades(bid.trades);
    std::cout << bid.restingQuantity << " units rest in the book\n";
}
```

```
[✓] MATCH | BUY #2 vs SELL #1 @ €10001 | 50 units traded
30 units rest in the book
```

[src/main.cpp](src/main.cpp) is a longer example, and the [Guide](docs/guide.md) explains each call.

## Building

It needs CMake 3.25 or later, a C++20 compiler and zlib, which the benchmark tools use.

```bash
cmake -DCMAKE_BUILD_TYPE=Release -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

To use it in your own project, see [Using it from another CMake project](docs/guide.md#using-it-from-another-cmake-project).

## Future work

A market simulator built on the feed, a faster tree for prices far from the market
([#38](https://github.com/wmarcos15/OrderBook/issues/38)), and prices of zero and below
([#39](https://github.com/wmarcos15/OrderBook/issues/39)).

## Use of AI

I used Claude, Anthropic's AI model, to help write this documentation. I decided the structure and what each page
covers. Claude drafted and edited the text, helped with the diagrams and the chart, and filled in the tables from the
benchmark results. It also checked the pages against the code, compiled and ran the C++ examples, and reviewed the
finished pages. The numbers themselves come from the benchmark harness in this repository.

## License

[MIT](LICENSE).
