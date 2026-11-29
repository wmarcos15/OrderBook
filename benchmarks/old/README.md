# Old benchmark results

The Google Benchmark suite these results came from was removed in [#22](https://github.com/wmarcos15/OrderBook/issues/22).
Its numbers are not comparable with the new harness described in the [main README](../../README.md#benchmarks).

### What is measured

Each scenario is a Google Benchmark function with 10 repetitions; the
reported figure is the **median** across repetitions, with mean, standard
deviation and coefficient of variation (CV) alongside. Google Benchmark
chooses the iteration count itself unless the scenario pins it.

| Scenario | Setup | Measured loop |
|---|---|---|
| `BM_AddOrder` | Empty book | Replays a 1 M-order two-sided [workload](#workload) in order; wraps around when exhausted. Orders cross, so the cost **includes matching**. |
| `BM_CancelOrderHit` | ~1.9 M GTC buys across 21 price levels (the 2 M-order workload with market orders skipped) | Cancels IDs `1, 2, 3, …` in sequence. 100 k iterations pinned, so the pool is never exhausted. |
| `BM_CancelOrderShuffled` | Same | Cancels the same orders' IDs in a random order, from a fixed seed, so each cancel lands somewhere else in memory. 100 k iterations pinned. |
| `BM_CancelOrderMiss` | Empty book | Cancels IDs that were never issued — a single failed lookup. |
| `BM_ModifyOrder_Friendly` | 2 M GTC buys, all at one price, qty 100 | Reduces each order to qty 50 at the same price. 100 k iterations pinned. |
| `BM_ModifyOrder_Unfriendly` | Same | Moves each order one tick down at the same qty — internally cancel + add. 100 k iterations pinned. |
| `BM_MatchOrder_Sweep` | 128 k resting asks in a ladder of consecutive prices, the same number at every level | One buy that sweeps exactly the next *n* levels and fills every order in them. 13 points: 1 to 64 levels holding one order each, and 1 to 64 orders at a single level. Iterations pinned so that each repetition uses up the ladder exactly. |

The cancel and modify scenarios deliberately use a **single-sided book**. If
orders could match during setup, some targets would already be filled and the
benchmark would silently measure the miss path. One side guarantees every
target is resting.

Because of that, the unfriendly `modifyOrder` figure excludes fill cost: the
internal `addOrder` finds no contra side and its match attempt returns at
once. What is measured is the cost of moving an order within the book. A
reprice that crosses the spread costs more, and how much more depends on the
book state at that moment — a property of the market, not of the engine.

### Matching cost

There is no single "matching cost" number, because it depends on what the
order crosses: sweeping one level with one resting order and sweeping eight
levels with fifty orders each are both realistic, and differ by an order of
magnitude. The meaningful measurement is a curve — cost as a function of how
much is swept — and `BM_MatchOrder_Sweep` measures two of them.

The naive version of this benchmark is not worth reporting. Liquidity is
consumed as it is matched, so a loop either exhausts the contra side and
silently degrades into the non-matching case, or replenishes it inside the
timed region and pays timer-pause overhead comparable to the operation
itself. This one never refills. The setup builds a single ladder of asks at
consecutive prices, each iteration sends one buy that sweeps exactly the next
*n* levels and fills every order in them, and the iteration count is pinned
so that the ladder is used up exactly when the repetition ends. The timed
region is one `addOrder` call and nothing else, and the benchmark reports an
error if the book is not empty afterwards.

![Matching-cost curves](matching_curves_plot.png)

| Levels swept, one order each | Median | Orders filled, one level | Median |
|---|---|---|---|
| 1 | 81.1 ns | 1 | 81.1 ns |
| 2 | 150.3 ns | 2 | 117.3 ns |
| 4 | 267.7 ns | 4 | 168.8 ns |
| 8 | 511.7 ns | 8 | 266.0 ns |
| 16 | 971.8 ns | 16 | 440.6 ns |
| 32 | 1 873.9 ns | 32 | 754.2 ns |
| 64 | 3 670.0 ns | 64 | 1 366.2 ns |

These are the curves of the engine with the order table, before the price
ladder. Both are close to straight lines: about **57 ns for each extra level** and **20 ns for each
extra order**. Sweeping a level that holds one order means filling that order
and then removing the level, so the difference between the two slopes, roughly
37 ns, is the price of removing a level: one node erased from the `std::map`
and one from the level-totals hash map. The 20 ns per order covers unlinking
the node, clearing its slot in the order table, returning the node to the pool
and appending a trade. On the v2.1.0 engine, run the same day, the slopes were
74 and 37 ns: the table made each order cheaper and left the price of removing
a level where it was, as the pool had done before it.

Two limits of the method. A ladder of 128 000 price levels is not a
realistic book; it is that long only so that it never runs out. And every
order is allocated one after another from a fresh pool, so neighbours in the
book are neighbours in memory, which a long-lived book would not enjoy. Both
flatter the absolute numbers. Neither affects a comparison between two
engines run through the same benchmark, which is what the curves are for.

### Environment

All runs were made on the same machine with the same build configuration.
The two September runs were made the same day, and each pair of November runs
within two minutes of each other.

| Field | Value |
|---|---|
| Build type | Release |
| Compiler | Apple clang 21 |
| OS | macOS |
| CPU | Apple M2 Max, 12 cores |
| CPU scaling | disabled (as reported by Google Benchmark) |
| L1 data / instruction | 64 KiB / 128 KiB |
| L2 unified | 4 MiB |
| Workload seed | 42 |
| Repetitions | 10 |
| Baseline run | 2026-09-06 18:10, load avg 1.68, code at `4b4fa81` — [`results_4b4fa81.json`](results_4b4fa81.json) |
| O(1)-cancel run | 2026-09-06 19:43, load avg 1.72, code at `v1.0.0` — [`results.json`](results.json) |
| v2.0.0 baseline run | 2026-11-16 01:25, load avg 3.73, code at `v2.0.0` plus the sweep scenario — [`results_v2-map.json`](results_v2-map.json) |
| v1.0.0 re-run | 2026-11-16 01:27, load avg 3.20, code at `v1.0.0` — [`results_v1-rerun.json`](results_v1-rerun.json) |
| v2.0.0 engine, for the pool comparison | 2026-11-24 12:27, load avg 3.13, code at `dcde386` — [`results_v2-map-rerun.json`](results_v2-map-rerun.json) |
| Pool run | 2026-11-24 12:28, load avg 2.50, code at `aafcef5` — [`results_v2-pool.json`](results_v2-pool.json) |
| v2.1.0 engine, for the table comparison | 2026-11-25 04:41, load avg 2.51, code at `e8c4ff9` — [`results_v2-pool-rerun.json`](results_v2-pool-rerun.json) |
| Table run | 2026-11-25 04:41, load avg 2.33, code at `1ad5f28` — [`results_v2-table.json`](results_v2-table.json) |

Google Benchmark prints two warnings on this platform, neither of which
affects the timings. It cannot read `hw.cpufrequency` on Apple Silicon (cores
scale dynamically and P/E cores run at different clocks), so the reported CPU
frequency is meaningless metadata. And it cannot set thread affinity on macOS,
so the process is not pinned to a core; the CV column below quantifies how
much stability that cost.

### Results: v2.0.0 baseline

| Operation | Median | Mean | Std dev | CV |
|---|---|---|---|---|
| `addOrder` | 155.5 ns | 155.4 ns | 1.85 ns | 1.19% |
| `cancelOrder` (hit) | 44.8 ns | 44.6 ns | 0.79 ns | 1.78% |
| `cancelOrder` (miss) | 1.98 ns | 1.98 ns | 0.002 ns | 0.11% |
| `modifyOrder` (friendly) | 11.3 ns | 11.4 ns | 0.33 ns | 2.87% |
| `modifyOrder` (unfriendly) | 83.8 ns | 83.9 ns | 0.25 ns | 0.30% |

A second full run made immediately afterwards agreed within 1% on every
scenario except the friendly modify, which moved by 0.4 ns.

**These figures are about 28% lower than the September ones further down,
and that is not the code.** The clearest evidence is the `cancelOrder` miss:
a single failed hash lookup, unchanged since the first version, went from
2.79 ns to 1.98 ns. Something about the machine changed in the two months
between the runs — operating system, toolchain or power state; the runs do
not say which. To separate the machine from the code, the v1.0.0 code was
rebuilt and run two minutes after the baseline:

| Operation | v1.0.0, re-run | v2.0.0 | Difference |
|---|---|---|---|
| `addOrder` | 160.4 ns | 155.5 ns | −3.1% |
| `cancelOrder` (hit) | 44.4 ns | 44.8 ns | +0.9% |
| `cancelOrder` (miss) | 1.98 ns | 1.98 ns | −0.1% |
| `modifyOrder` (friendly) | 9.07 ns | 11.3 ns | +24.9% |
| `modifyOrder` (unfriendly) | 83.7 ns | 83.8 ns | +0.1% |

![v1.0.0 against v2.0.0](comparison_v1_v2_plot.png)

So everything v2.0.0 added — owner IDs, the self-trade check on every match,
price validation against the tick and the band, the policy-aware `FOK` check
— costs nothing measurable on `addOrder`, `cancelOrder` or a repricing
modify. The `addOrder` difference is small enough to be drift, and the two
versions do not do identical work there: about 1% of v2.0.0's matches are
self-trades and are prevented. The one real cost is on the friendly modify,
2.2 ns on an operation that took 9. The likely cause is `validatePrice`,
which now runs on that path and contains an integer remainder
(`price % tickSize`).

The broader point is the one this project keeps making: the same code
measured 216 ns in September and 160 ns in November. Absolute numbers from
different days are not comparable, and every comparison from here on is made
back to back.

### Where the time goes

The benchmarks say how long each operation takes; a profile says what it
spends that time on. This is the profile of the v2.0.0 engine, the one the
rewrite started from. Each operation was run in a loop for five seconds
against the same Release library while macOS's `sample` recorded its call
stack every millisecond. Only the samples inside the operation itself are
counted, so the setup that builds the book is left out.

| Operation | Allocating and freeing memory | `orders_` hash map | Level-totals hash map | Everything else |
|---|---|---|---|---|
| `addOrder` (the mixed workload) | 35% | 28% | 7% | 30% |
| `cancelOrder` (hit) | 70% | 15% | — | 15% |
| Sweep, 64 levels of one order | 54% | 5% | 8% | 33% |
| Sweep, one level of 64 orders | 54% | 9% | 8% | 29% |

The hash map columns are lookups, inserts and erases, not counting the
memory for their nodes, which is in the first column. "Everything else" is
the `std::map` of price levels, the level lists, `shared_ptr` reference
counting and the book's own logic; the compiler inlines those into each
other, so a sampling profiler cannot separate them. The part of `std::map`
that does stay visible is 2% of `addOrder` and 7% of the 64-level sweep.

**Allocation is the largest cost of every operation.** A `cancelOrder` is
three frees and little else: the `Order`, its list node and its `orders_`
node, in roughly equal parts. In `addOrder` about a third of the allocation
time is the `Order` itself, about a fifth is the `orders_` node, and about a
fifth is something that is on no list of optimisations: the `trades` vector
inside `OrderResult`, allocated for every order that trades and regrown as
it fills.

**The `orders_` hash map is the second largest**, at 28% of `addOrder`
before its node allocations are counted. The table holds every live order,
so it is the one structure that does not stay in cache.

**The price map is small.** The structure a price ladder would replace —
the `std::map` and the level-totals hash map together — is around a tenth of
`addOrder`. It matters more when an order sweeps many levels, where removing
a level is 38 of the 101 ns each level costs. This is what the September
discussion at the end of this section predicted: the change that sounds most
significant is the one that matters least for the common path.

Limits: the table gives the middle of several runs, and the runs do not
agree to the digit. The allocation share came out between 33% and 36% for
`addOrder`, between 52% and 56% for the sweeps, and between 64% and 76% for
`cancelOrder`, whose measured loop is short and collects the fewest samples.
The ranking of the columns was the same in every run. And which allocation
belongs to which structure was read from a second build with inlining
disabled, which distorts timings and was used for nothing else.

The profile can be repeated with the tools in
[`benchmarks/profile/`](../profile): `orderbook_profile` runs one
operation in a loop, without the setup-heavy benchmark harness around it,
and `breakdown.py` attaches `sample` to it and adds up the result. They need
macOS.

```bash
cmake --build build --target orderbook_profile
python3 benchmarks/profile/breakdown.py            # all four operations
python3 benchmarks/profile/breakdown.py cancel --seconds 10
```

### Results: the order pool and intrusive queues

The first engine change that the profile above asked for: orders are taken
from a pool and linked into their level's queue through their own `prev` and
`next`, instead of a `std::make_shared` per order and a `std::list` node per
resting order. Nothing about the API or the behaviour changed, and no
existing test was edited.

The previous code (`main` at the v2.0.0 baseline) was built next to the new
code and the full suite was run on each, back to back, with the baseline run
a second time after the new one to see the drift. The second baseline run
agreed with the first within 2.2% on every scenario.

| Operation | v2.0.0 engine | With the pool | Change | CV (pool) |
|---|---|---|---|---|
| `addOrder` | 140.0 ns | **99.2 ns** | −29.1% | 1.20% |
| `cancelOrder` (hit) | 43.1 ns | **20.9 ns** | −51.5% | 2.02% |
| `cancelOrder` (miss) | 1.92 ns | **1.92 ns** | +0.1% | 0.10% |
| `modifyOrder` (friendly) | 10.8 ns | **8.3 ns** | −23.0% | 0.97% |
| `modifyOrder` (unfriendly) | 81.4 ns | **47.2 ns** | −42.0% | 1.89% |
| Each extra level swept | +97.3 ns | **+71.5 ns** | −26.5% | |
| Each extra order filled | +60.6 ns | **+35.7 ns** | −41.1% | |

![The v2.0.0 engine against the pool](comparison_v2_pool_plot.png)

The `cancelOrder` miss is the control: it never touches an order, and it did
not move. Everything else got faster, in proportion to how many allocations
it used to make. A cancel went from three frees to one, and takes half the
time; the extra cost of an order filled in a sweep fell by 41%, which is the
`Order` and its list node no longer being freed one by one.

**The profile agrees.** The same breakdown as above, run on both versions
for ten seconds each:

| Operation | Allocating and freeing | `orders_` hash map, with its nodes |
|---|---|---|
| `addOrder` | 32.9% → 28.0% | 36.1% → 40.2% |
| `cancelOrder` (hit) | 69.8% → 49.8% | 58.9% → 68.3% |
| Sweep, 64 levels of one order | 53.0% → 45.5% | 14.6% → 19.7% |
| Sweep, one level of 64 orders | 52.5% → 37.4% | 24.1% → 38.4% |

These are shares of a shorter operation, so a share can stay put while the
time it stands for shrinks: the allocation in `addOrder` is about 46 ns
before and about 28 ns after, and in `cancelOrder` about 30 ns before and
about 10 ns after. The allocation that left is the one this change targeted.
In the old `cancelOrder` the list node was freed in the book's own logic (26%
of the operation, now 3%), while the `Order` was freed inside the `orders_`
erase, which dropped the last reference to it. So the `orders_` column before
the change includes freeing the `Order`. In `addOrder`, allocation in the
book's own logic fell from 23% to 13%, and the `trades` vector is part of
what remains. The `orders_` hash map is now the largest single structure in
both: 40% of `addOrder` and 68% of `cancelOrder`, its node allocations
included. That is the next step.

Two limits. The profile shares are good to a few points, and one run of
`cancelOrder`, whose loop is short, can move by more. And the new book's
orders come from fresh, contiguous pool slots in these benchmarks, as the
old ones came from a fresh heap, which flatters both versions' memory
locality compared with a book that has been running for hours. The profile
script had to learn the new types to compare the two fairly: it recognised
the `orders_` map by the name of its old value type, so on the first run of
the new code that work was counted as "book logic".

### Results: the paged order table

The second engine change, and the step the pool's profile pointed to: the
`orders_` hash map is replaced by the paged table described under
[Design](../../README.md#core-data-structures). Nothing about the API or the behaviour
changed, and no existing test was edited.

The v2.1.0 engine and the new one were built next to each other and the full
suite was run on each, back to back, three times in turn. The table shows the
first pair. The other runs agreed with it within 3%, except for the in-order
cancel on the old engine, which moved by up to 6%.

| Operation | v2.1.0 engine | With the table | Change | CV (table) |
|---|---|---|---|---|
| `addOrder` | 105.1 ns | **73.2 ns** | −30.4% | 0.57% |
| `cancelOrder` (hit) | 23.3 ns | **5.7 ns** | −75.4% | 4.35% |
| `cancelOrder` (shuffled) | 231.4 ns | **61.3 ns** | −73.5% | 2.23% |
| `cancelOrder` (miss) | 1.97 ns | **1.18 ns** | −39.9% | 0.57% |
| `modifyOrder` (friendly) | 8.6 ns | **6.7 ns** | −21.6% | 3.05% |
| `modifyOrder` (unfriendly) | 48.7 ns | **23.8 ns** | −51.2% | 2.28% |
| Each extra level swept | +74.0 ns | **+56.8 ns** | −23.2% | |
| Each extra order filled | +37.0 ns | **+20.2 ns** | −45.4% | |

**The shuffled cancel is the one to read.** Cancelling in ID order is the best
case for this table, because consecutive IDs sit in consecutive slots, and
also for the pool, whose nodes were handed out in the same order. Real cancels
do not arrive that way, so `BM_CancelOrderShuffled` was added before the
change and run on both sides. It costs about ten times as much as the in-order
cancel on either engine, and the table takes off about the same share of
both.

It is also the least repeatable number here. An earlier set of runs, a few
minutes before and otherwise within 6% of these, measured 210 ns before and
46 ns after, with a spread of 12% between the repetitions of the new engine.
The later runs, with a spread of about 2%, are the ones reported, and they
give the smaller gain. Why the first ones were faster was not established.

The miss is no longer a control, as it was for the pool: it is a lookup, and
the lookup is what changed. In this benchmark the book is empty, so the new
one compares the ID with the size of an empty list and returns.

The profile has not been repeated for this step. It will be, together with a
comparison chart, once the price levels have been replaced as well.

### Results: the price window

The third engine change: the array with one level per legal price is replaced
by the window and the two maps described under
[Design](../../README.md#core-data-structures). The API does not change. The behaviour does
in one way, which is the point: a price far from the market is no longer
rejected, and the default band grew from 100,000 prices to every positive
`Price`. The tests that changed are the ones about the default band and about
which prices are legal.

The v2.2.1 engine and the new one were built next to each other and the full
suite was run on each, back to back, on 2026-11-27. Both use the
default band of each version: 100,000 prices for v2.2.1, every positive `Price`
with a window of 65,536 for the new engine. A smaller window moves more often and
sends more of a sweep through the maps; a larger one costs memory. Against 16,384 the
default was measured to be faster in a sweep and in far orders, at four times
the memory, and was chosen for that. The results are in
[`results_v2-ring.json`](results_v2-ring.json). The drift, far, memory and creation
rows come from a separate benchmark project, not in the repo yet; it joins the
suite with [issue #22](https://github.com/wmarcos15/OrderBook/issues/22).

| Operation | v2.2.1 engine | With the window | Change | All levels in the window |
|---|---|---|---|---|
| `addOrder` | 40.5 ns | **42.8 ns** | +6% | — |
| `cancelOrder` (hit) | 4.1 ns | **4.1 ns** | +1% | — |
| `cancelOrder` (shuffled) | 39.5 ns | **43.3 ns** | +9% | — |
| `modifyOrder` (friendly) | 4.8 ns | **4.5 ns** | −7% | — |
| `modifyOrder` (unfriendly) | 10.8 ns | **12.1 ns** | +13% | — |
| Sweep, 1 level of one order | 27.5 ns | **48.5 ns** | +76% | 28.9 ns (+5%) |
| Sweep, 64 levels of one order | 1,083 ns | **1,986 ns** | +83% | 1,178 ns (+9%) |
| Price drifting across the band | 20.0 ns | **21.9 ns** | +10% | — |
| Rest and cancel at a price far from the others | 9.2 ns | **13.4 ns** | +45% | — |
| Memory of a default book | 2.4 MB | **1.6 MB** | −35% | — |
| Creating a default book | 48 µs | **32 µs** | −34% | — |

Two scenarios are new, because the old ones never leave the window. In the
drift one, the market price walks across many more ticks than the window holds,
with orders around it, so the window moves over and over and levels cross
between it and the maps. In the far one, an order rests at a price outside the
window and is cancelled, again and again, which is one map node each time. The
last column is the same build with a window of 262,144, larger than the 128,000
prices the sweep benchmark rests, so that no level it sweeps is in a map; it is
filled in only where the default window leaves levels outside. The last two
rows are not time per operation: one is the memory a default book
takes and the other what it takes to create one.

**The accepted costs are on the hot paths.** `addOrder` and a `modifyOrder`
that changes the price now have to tell whether the price is inside the window
and whether the order is a new best near an edge, and that is the
+6% and +13% above. The
cancel and the friendly modify do not do that, since they work from the node.

**The sweeps across levels are the ones to read.** The sweep benchmark rests
128,000 asks at consecutive prices, twice the window, and a sweep never moves
the window, so half of the levels it eats are in a map. Each of those costs
about 40 ns more than a level in the window, and every point of the curve is
about 80% slower: one level of one order goes from 27.5 ns to 48.5 ns, 64
levels from 1,083 ns to 1,986 ns. With a window larger than the ladder
(262,144) the same sweeps take 28.9 ns and 1,178 ns, close to v2.2.1. The sweep
of many orders at one level is unchanged.

**A window move is not in the table above.** In the drift scenario it is part
of the average. Its cost for a single move is in the
[Design](../../README.md#core-data-structures) section: about 1 µs for a typical book and
2.9 ms when 32,768 levels leave at once. Those figures are current behaviour, and a faster tree for the
outside would change them.

One limit. The workload around the market is the same synthetic one as before,
so it never leaves the window by itself, which is why the drift and far
scenarios exist; real order flow would show how often moves happen, and that
is [issue #22](https://github.com/wmarcos15/OrderBook/issues/22).

### Results: the O(1) `cancelOrder` change (September)

This is the earlier experiment, kept as it was written. Its absolute figures
are higher than the ones above for the reason just given; the comparison
inside it holds, because its two runs were made together.

**Baseline** — `cancelOrder` reaches its level through `bids_[price]` and
`bidsData_[price]`:

| Operation | Median | Mean | Std dev | CV |
|---|---|---|---|---|
| `addOrder` | 204.8 ns | 205.0 ns | 1.03 ns | 0.50% |
| `cancelOrder` (hit) | 89.4 ns | 89.5 ns | 0.87 ns | 0.97% |
| `cancelOrder` (miss) | 2.72 ns | 2.72 ns | 0.003 ns | 0.11% |
| `modifyOrder` (friendly) | 15.1 ns | 15.3 ns | 0.64 ns | 4.18% |
| `modifyOrder` (unfriendly) | 123.3 ns | 124.6 ns | 2.01 ns | 1.61% |

**After storing level pointers in `OrderEntry`** — the current code:

| Operation | Median | Mean | Std dev | CV | vs. baseline |
|---|---|---|---|---|---|
| `addOrder` | 215.9 ns | 216.9 ns | 3.16 ns | 1.46% | **+5.4%** |
| `cancelOrder` (hit) | 63.4 ns | 63.5 ns | 1.24 ns | 1.95% | **−29.1%** |
| `cancelOrder` (miss) | 2.79 ns | 2.79 ns | 0.014 ns | 0.49% | +2.4% |
| `modifyOrder` (friendly) | 12.2 ns | 12.2 ns | 0.31 ns | 2.56% | **−18.7%** |
| `modifyOrder` (unfriendly) | 117.2 ns | 117.2 ns | 1.59 ns | 1.36% | −5.0% |

Median is the headline figure because one scheduler interruption in one
repetition inflates the mean and leaves the median alone. The CVs on the
sub-20 ns figures look large because at that scale a fraction of a nanosecond
of spread is a large relative one; the same absolute spread on `addOrder`
would read as 0.2–0.3%.

The `addOrder` regression was checked rather than assumed. The two runs above
are 90 minutes apart, so part of the +5.4% could be drift. Rebuilding the
baseline code and running it back-to-back with the new code in the same
session gave `addOrder` 212.3 ns (old) against 219.7 and 216.8 ns (new, two
runs), and `cancelOrder` 92.2 ns (old) against 64.4 and 64.2 ns (new). So:
roughly 3% of the `addOrder` difference is real and the rest is drift, and
the `cancelOrder` improvement is fully reproducible.

### Reading the September results

**A miss is the floor.** 2.8 ns for a cancel that finds nothing is a single
failed `unordered_map` lookup — a useful reference for what "essentially free"
looks like on this hardware.

**What removing the price lookups was worth.** The change took three things
out of the `cancelOrder` hit path: a `std::map` descent over a 21-node tree, a
hash lookup into a 21-entry `unordered_map`, and a `shared_ptr` copy (the
entry is now bound by reference rather than copied out). Together they cost
26 ns — 29% of the operation. The friendly `modifyOrder` path lost only the
hash lookup, and dropped 2.8 ns, which puts a price on a hot hash lookup and
leaves roughly 23 ns for the tree descent plus the refcount pair.

That is more than the design discussion predicted. Before measuring, the
argument was that a 21-node tree hammered on every call is L1-resident, so
its descent is "a handful of hot pointer hops" and not where the time goes.
Cache residency was true; "not where the time goes" was not. Each level of
the descent is a dependent load followed by a comparison whose outcome
depends on the price, so the branch predictor cannot learn it, and five
levels of that add up even when every line hits L1. The lesson is the same
one the project keeps returning to, from the other direction: reasoning
about what is cheap is unreliable at this scale, and the only fix is to
measure.

**The 10× gap inside `modifyOrder`.** Trimming size in place is 12 ns: one
hash lookup, one subtraction, one aggregate update through a stored pointer,
no allocation, no tree. Repricing is 117 ns because it is a cancel followed
by an add — three allocations and two frees per call. That ratio is what a
participant pays for moving a price rather than trimming size, and it is the
reason exchanges distinguish the two.

**Unfriendly modify is not cancel + add.** 63 + 216 would predict ~280 ns,
not 117. The difference is book shape: this scenario holds orders at only two
price levels, so the internal `addOrder` resolves its map insert in a two-node
tree with one comparison, and its match attempt exits immediately against an
empty ask side. The `addOrder` benchmark spans 21 levels with a live contra
side. The two figures are measured under genuinely different conditions and
should not be added.

**What `cancelOrder` still costs, and why.** At 63 ns a hit is 23× a miss,
and it is now doing no lookup by price at all. What remains is one `orders_`
lookup into a 1.9 M-entry table that does not fit in cache, a list-node
unlink on a node allocated at some arbitrary point in the heap, a
`LevelData` update, and the `orders_` erase. Those are cache misses on
scattered heap memory, and no change to the algorithm makes them cheaper —
only a change to where the memory lives.

**What would change for raw throughput,** in rough order of expected payoff:
pool-allocate `Order` objects and list nodes from a contiguous arena, which
attacks the scatter directly; fold `LevelData` into the map node so a level
is one allocation and `OrderEntry` shrinks back to one pointer; replace
`shared_ptr` with raw pointers plus explicit ownership rules, removing the
atomic refcount; and only then swap the ordered map for a flat price-indexed
array. The last of those sounds most significant and would probably matter
least — which is the point of having measured rather than assumed.

## Workload

Benchmarks replay a synthetic order flow from
`benchmarks/workload.cpp` (deleted in #22). The generator is seeded
(`std::mt19937`), so a given seed always produces the same sequence and
results are comparable across runs and machines.

| Parameter | Value |
|---|---|
| Order types | 90% GTC\*, 5% market, 4% IOC, 1% FOK |
| Side | 52% buy / 48% sell |
| Prices | mid 10 000, uniform ±10 ticks (21 levels) |
| Quantities | uniform [1, 100] |

\* `OrderType::GTC` here means *any resting limit order*, not the GTC
time-in-force flag specifically. See the note under Sources — the distinction
matters for reading the empirical figures.

Prices cluster around a mid rather than being drawn uniformly at random so
that orders actually cross and the matching engine is exercised; a workload
that never matches measures insertion alone. The side split is deliberately
slightly imbalanced: real flow is never exactly symmetric, and a perfect 50/50
split is an artificial condition that can hide behaviour appearing only under
imbalance.

### Sources for the order type distribution

The distribution above is a modelling choice *informed by* the studies below,
not derived from them. None of them reports a message-count breakdown by
time-in-force, and they measure different things — exchange message counts,
executed share volume, orders received by retail brokers — so their numbers
are not directly comparable with each other or with this workload. What they
do establish is the shape: resting limit orders dominate message flow by a
wide margin, and aggressive orders (market, IOC) are a small minority of
arrivals.

- **Hautsch, N. & Huang, R. (2011).** "Limit Order Flow, Market Impact and
  Optimal Order Sizes: Evidence from NASDAQ TotalView-ITCH Data." Working
  paper, version August 2011. <https://ssrn.com/abstract=1914293>
  NASDAQ, October 2010, 10 stocks. Limit order submissions outnumber trades by
  roughly 20–40×; computed from their Tables 2–3, market orders are about 2–5%
  of limit-plus-market arrivals across the ten stocks. More than 95% of limit
  orders are cancelled without execution, most within one second, and only
  about 8.2% of limit orders are placed inside the spread.

- **Hasbrouck, J. & Saar, G. (2013).** "Low-Latency Trading." *Journal of
  Financial Markets* 16(4), 646–679.
  NASDAQ, October 2007 and June 2008, ~350–400 large-cap stocks. Mean daily
  per stock in 2007: 45,508 limit submissions, 40,943 cancellations and 3,791
  marketable-order executions (54,287 / 50,040 / 3,694 in 2008).
  Cancellations are roughly 90–92% of submissions, and marketable orders are
  roughly 6–8% of incoming orders.

- **Li, S., Ye, M. & Zheng, M. (2023).** "Refusing the Best Price?" *Journal
  of Financial Economics* 147(2), 317–337. Earlier working-paper title: "Who
  Uses Which Order Type and Why?" (NBER w28515, 2021),
  <https://www.aeaweb.org/conference/2021/preliminary/paper/fTA36fyF>.
  Figures here are from the working paper (NYSE proprietary order data,
  December 2009, 109 stocks); the published version covers Jan 2010–Mar 2011.
  Shares of executed share volume, double-counted: plain market 4.3%, plain
  IOC 2.7%, ISO 15.0%, DNS IOC 10.9%, DAY limit 23.1%, DNS limit 19.5%, GTC
  plain limit 0.05%. Market and plain IOC together are about 7% of volume; all
  IOC-type orders (plain IOC + ISO + DNS IOC) about 29%. These are
  executed-volume shares, not order counts.

- **Anand, A., Samadi, M., Sokobin, J. & Venkataraman, K. (2025).** "Retail
  Limit Orders." Working paper, first version April 2024, this version March
  2025.
  <https://microstructure.exchange/papers/Retail%20Limit%20Orders%2004082025.pdf>
  FINRA OATS data, May 2020, 19 U.S. retail brokers, 300 stocks, ~27.3 million
  orders. Limit orders are 25.5% of retail orders, 30% of submitted shares and
  18.5% of executed shares; 74% of retail limit orders are placed behind the
  best quotes; marketable and limit orders together make up about 90% of
  retail orders. The inference that institutional and algorithmic flow must
  therefore be more limit-heavy than retail flow is mine, from comparing this
  paper with the two NASDAQ studies above, not a conclusion of the authors —
  and the two data types differ (broker-received retail orders vs. exchange
  messages that include fleeting HFT orders).

How the workload parameters relate to these sources:

- **GTC 90%.** "GTC" in this project means any resting limit order,
  regardless of time-in-force. Read that way, the ~90% share is consistent
  with both NASDAQ studies, where limit submissions are 92–97% of arrivals.
  It is not a claim about the GTC flag specifically: on the NYSE, orders
  actually flagged GTC were about 0.05% of volume (Li et al.), with DAY the
  dominant time-in-force.
- **Market 5%.** Sits between the ~2.5% implied by Hautsch & Huang and the
  ~6–8% implied by Hasbrouck & Saar.
- **IOC 4%.** A design choice. Li et al. put plain IOC at 2.7% of NYSE
  executed volume, but IOC-type orders as a whole at ~29%, and neither figure
  is a message count; there is no clean empirical anchor for this parameter.
- **FOK 1%, 52/48 side split, uniform ±10-tick prices.** Not supported by any
  of the above. FOK is included so the code path is exercised; the side
  imbalance and price distribution are chosen for the reasons given above.
