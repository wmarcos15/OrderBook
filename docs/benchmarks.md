# Benchmarks

[Home](../README.md) · [Guide](guide.md) · [Market feed](market-feed.md) · [Design](design.md) · **Benchmarks** · [Changelog](../CHANGELOG.md)

The benchmarks answer one question: is a version of the engine faster or slower than another one, and by how much.
Each version is built as its own shared library, and one driver runs every library on the same inputs: trading days
from Nasdaq and Coinbase replayed order by order, and single operations on generated books. A result is the ratio of
the time per operation of two versions with a 95% interval, and it counts as a change only when the whole interval is
more than 1% away from equal. Everything runs on one thread of an Apple M2 Max under macOS, built in Release with
Apple clang 21.

## Results

v3.0.0 against v2.3.1, from session `2026-12-22-120924` with `benchmarks/plans/v3.json`: 216 runs, none failed
(summary in `benchmarks/results/v3.0.0.json`). In short, v3 holds about half the memory, and cancels, shrinks in
place and small sweeps are slower.

### Real days

Time per operation over the first 5,000,000 operations of each day, with the feed off:

| Day | v2.3.1 | v3 | Change | 95% interval |
|---|---|---|---|---|
| Nasdaq NVDA, 2025 | 17.9 ns | 18.2 ns | +1.3% run more | -0.2% to +2.5% |
| Nasdaq QQQ, 2025 | 18.3 ns | 18.5 ns | +0.7% run more | -1.0% to +1.4% |
| Coinbase BTC, 2026-11-01 | 18.3 ns | 18.9 ns | +3.5% slower | +2.7% to +4.2% |

The change is the ratio against v2.3.1 from the paired rounds, with its verdict (see [Method](#method)). BTC is
slower. The intervals of NVDA and QQQ cross the 1% limit, so 6 rounds cannot settle them. A session of 12 rounds
earlier that day, on the same engine, was tighter: NVDA +1.3% (+1.0% to +1.6%), just enough to count as slower, QQQ
+0.2% (+0.1% to +0.6%), equal within noise, and BTC +4.0% (+3.6% to +4.3%).

### Memory

Live bytes at the end of the day:

| Day | v2.3.1 | v3 |
|---|---|---|
| Nasdaq NVDA, 2025 | 83 MB | 43 MB |
| Nasdaq QQQ, 2025 | 66 MB | 31 MB |
| Coinbase BTC, 2026-11-01 | 78 MB | 37 MB |

Live bytes are the blocks the process holds at the last reading, less than 100,000 operations before the end of the
day. About 24 MB of them is the driver's read buffer, the same for every library. Without it, the book went from 59 to
19 MB on NVDA, from 42 to 7 MB on QQQ and from 54 to 13 MB on BTC: the [order table](design.md#the-order-table) now
gives back the pages of old orders.

### The market feed

v3 with the feed on against v3 with it off. The feed build creates the book with `BookConfig::feed` set and calls
`clearEvents()` after every call, without reading the messages.

| Day | Feed off | Feed on | Change | 95% interval |
|---|---|---|---|---|
| Nasdaq NVDA, 2025 | 18.2 ns | 20.3 ns | +11.4% slower | +10.1% to +12.0% |
| Nasdaq QQQ, 2025 | 18.5 ns | 20.8 ns | +12.5% slower | +10.7% to +13.3% |
| Coinbase BTC, 2026-11-01 | 18.9 ns | 20.7 ns | +9.5% slower | +9.0% to +10.3% |

### Single operations

Single operations on the typical generated book, the timed half of each scenario. The v2.3.1 column is its median
time per operation; the other two are ratios with their verdict.

| Operation | Scenario | v2.3.1 | v3 against v2.3.1 | Feed on against v3 |
|---|---|---|---|---|
| Add to a level | `add_join` | 8.8 ns | -1.0% run more | +24.9% slower |
| Add a new level | `add_new_level` | 9.7 ns | -6.9% faster | +26.6% slower |
| Cancel from the middle of a level | `cancel_middle` | 8.1 ns | +14.5% slower | +21.8% slower |
| Cancel an ID that is not resting | `cancel_miss` | 1.4 ns | +19.0% slower | +34.5% slower |
| Shrink an order in place | `modify_down` | 5.7 ns | +27.0% slower | +50.1% slower |
| Modify to a new price | `modify_price_new` | 29.5 ns | -1.3% faster | +11.4% slower |
| IOC at the best price | `ioc_best` | 31.2 ns | +7.6% slower | +6.8% slower |
| Sweep 1 level | `sweep_window_1` | 169 ns | +16.1% slower | +9.7% slower |
| Sweep 16 levels | `sweep_window_16` | 655 ns | +6.2% slower | +13.8% slower |
| Depth of 100 levels | `depth_100` | 1,124 ns | -2.8% faster | -0.1% equal within noise |
| Move the window with 32,000 levels in it | `window_move_32k` | 1.50 ms | -39.2% faster | +0.2% run more |
| Create a book with a 65,536-price window | `create_64k` | 11.9 µs | +63.9% slower | -4.0% run more |

The last two build their own book instead of using the typical one.

A cancel does more than in v2.3.1: it returns a result, and the table checks whether the order's page is nearly empty.
Together they cost about 1 ns on a cancel of 8 ns.

Creating a book has a third more window to zero, since a level takes 32 bytes instead of 24. It runs a third more
instructions but takes 64% more time, and I have not looked for the rest. The window move runs almost the same
instructions as before, so its gain does not come from doing less work.

### The slowest cancels

The latency pass times single operations. These are the cancels of each day, in cycles. Reading the cycle counter is
about 440 of them, which is most of a median, and at the 3.5 GHz of a performance core 5,000 cycles are 1.4 µs.

| Day | p50, v2.3.1 | p50, v3 | p99, v2.3.1 | p99, v3 | p99.99, v2.3.1 | p99.99, v3 |
|---|---|---|---|---|---|---|
| Nasdaq NVDA, 2025 | 490 | 495 | 724 | 696 | 2,056 | 6,676 |
| Nasdaq QQQ, 2025 | 491 | 495 | 557 | 568 | 1,674 | 4,771 |
| Coinbase BTC, 2026-11-01 | 504 | 506 | 725 | 729 | 2,239 | 4,990 |

The cancel in the middle and the 99th of 100 barely change. The slowest 1 in 10,000 takes 2.2 to 3.2 times as long,
because it is the one that gives up a page of the order table, and that means reading through the page's 4,096 slots.
Of the 606 cancels that were at p99.99 or above in both readings, 595 gave up a page. It is the price of the memory
above, and [Design](design.md#trade-offs) explains the choice.

Immediate or cancel orders have a longer tail too. Their p99.9 went from 3,471 to 7,385 cycles on NVDA, from 3,957 to
12,563 on QQQ and from 3,107 to 5,759 on BTC. Most of the slowest ones gave up a page on NVDA and about half on BTC,
but almost none on QQQ, so pages do not explain that day.

Each figure is the mean of the two readings of one process per library, so read them as sizes, not as verdicts.

### Noise

The calibration loop varied by 0.15% to 0.34% between processes, and 288 of 3,582 samples per library were disturbed.
The verdicts on the three days are the same without the disturbed samples.

## How it got here

I measured every release up to v2.3.1 on the same inputs in one session. From v1.0.0 to v2.3.1, an operation on the
NVDA day went from 109.4 ns to 17.9 ns, an 84% cut. Two steps did most of it: the order pool in v2.1.0, and the order
table with the price ladder in v2.2.0. The window in v2.3.0 made the generated day 15.8% slower. That is what accepting
any legal price costs. v3.0.0 spends its changes on memory, results and the feed, not on speed.

![Median time per operation on the NVDA trading day, one bar per engine: v1.0.0 109.4 ns, v2.1.0 67.1 ns, v2.3.1 17.9 ns, v3.0.0 18.2 ns](../benchmarks/results/releases.png)

The chart shows the NVDA day on the four engines that differ most; the two blue bars share their structures. The first
three bars come from the session of every release and v3.0.0 from the one under [Results](#results). They can stand side
by side because v2.3.1 ran in both sessions and took 17.9 ns in both.

Every release from v1.0.0 to v2.3.1 was measured in session `2026-12-02-012750` with `benchmarks/plans/releases.json`:
6 rounds, check and speed passes only (summary in `benchmarks/results/releases-2026-12-02.json`). The v3.0.0 row is
from session `2026-12-22-120924`, which did not run the generated day. The table gives the median time per operation,
in ns, over the first 5,000,000 operations of each input. v2.2.0 and v2.2.1 skip the real days: their price ladder
holds a level for every price of the band, and a real day's band is over the harness's limit of 1,000,000 prices for
them. On BTC, v2.3.1 took 18.5 ns in the session of every release and 18.3 ns in the v3.0.0 one, so take the change to
v3.0.0 from the second table, not from the rows of the first.

| Release | What changed in the engine | NVDA | QQQ | BTC | Generated |
|---|---|---|---|---|---|
| v1.0.0 | Price levels in two sorted `std::map`s, orders found by ID in a `std::unordered_map`, each resting order a `std::shared_ptr` in a `std::list` at its level. Cancel is O(1) | 109.4 | 133.4 | 119.1 | 151.1 |
| v2.0.0 | The final public API (tick, band, owners, self-trade prevention, depth) on the same map-based engine | 110.8 | 133.8 | 120.9 | 151.6 |
| v2.1.0 | Order pool and intrusive queues: orders live in chunks the book owns, and each level is a queue through them | 67.1 | 85.3 | 88.4 | 103.7 |
| v2.2.0 | Paged order table for lookup by ID, and a price ladder: one level per legal price in an array, with a bitmap per side | skipped | skipped | skipped | 21.5 |
| v2.2.1 | Bug fixes | skipped | skipped | skipped | 20.7 |
| v2.3.0 | The window: 65,536 prices around the market in the ladder, the rest in two maps, so any legal price is accepted | 18.9 | 19.4 | 19.2 | 24.0 |
| v2.3.1 | Faster depth reads, the `Order` constructor inlined, the match skipped when nothing crosses | 17.9 | 18.3 | 18.5 | 23.1 |
| v3.0.0 | Market feed, 64-bit quantities, order results with states, an order table whose memory follows the resting orders | 18.2 | 18.5 | 18.9 | not run |

The changes between releases, each from the paired rounds of one session:

| Comparison | NVDA | QQQ | BTC | Generated |
|---|---|---|---|---|
| v1.0.0 to v2.0.0 | +1.2% run more | +0.3% equal within noise | +1.1% run more | +0.3% equal within noise |
| v2.0.0 to v2.1.0 | -39.5% faster | -36.1% faster | -27.1% faster | -31.6% faster |
| v2.1.0 to v2.2.0 | | | | -79.2% faster |
| v2.2.0 to v2.2.1 | | | | -3.6% faster |
| v2.2.1 to v2.3.0 | | | | +15.8% slower |
| v2.3.0 to v2.3.1 | -5.1% faster | -5.6% faster | -4.2% faster | -3.7% faster |
| v2.3.1 to v3.0.0 | +1.3% run more | +0.7% run more | +3.5% slower | |
| v1.0.0 to v2.3.1 | -83.6% faster | -86.3% faster | -84.5% faster | -84.7% faster |

![One operation on a typical book: v2.0.0 against v2.3.1](../benchmarks/results/operations.png)

Single operations on the typical generated book, v2.0.0 against v2.3.1, from the session of every release. Every
operation in the chart got faster except a depth read of 10 levels, which is 18.5% slower.

## Method

**Libraries.** `build_libs.sh` compiles the engine at a git revision, or the working tree, together with the
harness's replay loop and scenarios, into one shared library per version. Every version gets the same flags
(`-std=c++20 -O3 -DNDEBUG`), and a small adapter covers the API differences between versions. The driver,
`orderbook_bench`, loads one library with `dlopen` and calls it through a small C interface, so every version runs
the same loop. One process runs one library on one input in one pass, and nothing else runs at the same time. A
session copies its libraries into the session folder under names of the same length.

**Passes.** Each input is measured in up to five passes. A plan says which ones.

| Pass | What it does |
|---|---|
| check | Plays the whole input and compares the engine's answers with the file: the ID of every new order, the fill of every IOC, and every 4,096 operations the best prices, their quantities and the number of resting orders. At the end the checksum must match the file's |
| speed | Warms up on a book it then throws away (the opening book and the first 1,000,000 operations), builds a fresh book and times samples of 1,000,000 operations. Five samples by default, so the first 5,000,000 operations after the opening book. The result of a process is the median time per operation of its samples |
| latency | Times single operations with the cycle counter. Each pass over the input reads every 64th operation, and the input is played 128 times, so each operation is read twice. Percentiles up to p99.99 per kind (add, cancel, modify in place, modify that moves, IOC) and a list of the slowest 0.1% |
| memory | Plays the whole input once, untimed, and writes the physical footprint, the live bytes and the resting orders every 100,000 operations |
| labels | Plays the input on a build with the engine's counters, which marks every operation that allocated, moved the window, created a map level, added a pool chunk or a node chunk, added a page to the order table or moved it, or traded. The report joins these marks with the slowest operations |

Every process stops if its footprint goes over 2,048 MB.

**Run order.** A session follows a plan, a JSON file in `benchmarks/plans/` that names the libraries, the inputs
with their passes, the rounds and the pairs to compare. The check passes run first. Then come the speed rounds: in
each round every input runs every library twice, once in an order shuffled with the plan's seed and once in the
reverse order (A B C C B A), so a slow drift of the machine falls on both sides of a comparison. Latency and memory
follow, one process per library and input, and the labels pass last, on the labels build only. A library that
fails or is skipped on an input is left out of every later run on that input.

**Verdicts.** For each pair of libraries, each round gives one ratio new/base: the geometric mean of the new
library's two processes over the base library's two. The ratio reported is the median over the rounds, and its 95%
interval comes from a sign test on them, with no assumption about the shape of the noise. With 6 rounds the
interval is the range of the six ratios; with 12 it leaves out the two lowest and the two highest.

| Verdict | When |
|---|---|
| slower | The whole interval is above +1% |
| faster | The whole interval is below -1% |
| run more | The interval contains +1% or -1%, or there are fewer than 6 rounds |
| equal within noise | The interval lies between -1% and +1% |

**Disturbed samples.** Every sample records the core it started and ended on, its cycles, its cycles on the
performance cores and its CPU time. A sample is disturbed when it started or ended on an efficiency core, ran some
of its cycles off the performance cores, or got less than 99% of its wall time as CPU time. The report gives every
verdict twice, with all samples and without the disturbed ones.

**Calibration loop.** Every process except the check runs a fixed chain of 10,000,000 dependent multiplies five
times before its real work. Its time depends only on the machine, so its spread between processes is the noise of
the session. `health.md` reports it, with failed and skipped runs, bad checksums, disturbed samples and instructions
per operation for each library.

**A quiet machine.** A busy machine can hide a difference of a few percent. Before a session:

- plug in the AC power and switch Low Power Mode off,
- close the menu-bar apps and everything else that is open,
- leave nothing printing to a terminal: streaming text raises the interruptions on every performance core.

`run_session.py` refuses to start on battery or in Low Power Mode unless given `--force`. It runs under
`caffeinate`, writes its progress to `progress.log` in the session folder and prints one line at the end. It records
the state of the machine at the start and at the end (power, load, idle time, Spotlight, Time Machine, thermal
notes) in `session.json`.

## Inputs

**Real days.** A converter turns a day of market messages into a replay file. The first part of the file is the
opening book, played untimed; the timed part is the rest of the day as adds, cancels, modifies and IOC orders, in the
order the engine would see them. Executions become IOC orders that take exactly the orders the exchange filled,
where the engine would match them that way. The file also holds the expected answers the check pass compares with.

| Input | Source | Opening book | Timed operations | Replay file |
|---|---|---|---|---|
| `itch-2025-nvda` | NVDA, Nasdaq TotalView-ITCH 5.0, 2025-12-08 | 30,337 orders | 8,954,717 | 216 MB |
| `itch-2025-qqq` | QQQ, the same Nasdaq file | 1,777 orders | 13,474,757 | 324 MB |
| `cb-2026-11-01-btc` | BTC-USD, Coinbase through Tardis, 2026-11-01 | 100,139 orders | 17,703,377 | 427 MB |

- **Nasdaq ITCH.** One file holds every stock for the whole day: 8.8 GB compressed for 2025-12-08
  (`S120825-v50.txt.gz`). The orders alive at 9:30 make the opening book, and the timed part runs to 16:00.
  `fetch_itch.sh` downloads a file from Nasdaq's public site in 8 parts.
- **Coinbase, through Tardis.** The order-by-order messages of BTC-USD for one UTC day, in 24 hourly files, 775 MB
  compressed. The first full book snapshot in the data makes the opening book. Tardis serves the first day of each
  month for free, and `fetch_tardis.sh` downloads one day a minute at a time (1,440 requests).

Both fetch scripts print what they will download and ask first. They resume where they stopped.

`make_inputs.sh` turns the downloads into replay files. Besides the three days above it can build QQQ on 2020-01-30
and 2021-07-13, the stock with the median message count, the 500 busiest stocks as many books at once, and BTC-USD on
2026-06-01 and 2025-12-01. Every real day also gets a `-clip` copy that keeps a band of 1,000,000 prices, so v2.2.0
and v2.2.1 can run it; `full.json` uses them. The converters write a JSON file next to each replay file with the
source file's hash, the counts of what was converted or dropped, and statistics of the order flow.

**Generated inputs.** The generator, `orderbook_gen`, writes synthetic order flow from tables counted on the Nasdaq
order flow of 2025-12-08 (`benchmarks/calibration/itch-2025-12-08-top20.txt`). Its `typical` preset is shaped like
QQQ and its `large` preset like NVDA. Generated files are labelled as generated in their JSON file.

| Input | What it is |
|---|---|
| `gen-typical-drift0` | 10,000,000 generated operations on the typical preset, with no drift of the price |
| `gen-{typical,large}-drift{0,1k,10k,100k}` | The same on both presets, with the market drifting at four speeds |
| `bg-typical` | A typical opening book of 27,423 orders and no timed part, the background of the scenarios |
| `bg-large` | A large opening book of 171,274 orders, the other background |

**Scenarios.** `benchmarks/lib/scenarios.cpp` has 35 scenarios, each timing one kind of operation on a background
book: adds, cancels at the head, middle or tail of a level, cancels of IDs that are not resting, modifies, IOC orders,
sweeps of 1 to 64 levels inside and outside the window, failed FOK orders, depth reads, adds far from the market,
window moves and book creation. Operations run in batches of 256. Each batch is timed, then undone and the undo timed
apart, so the book is the same before every batch. `v3.json` and `releases.json` run every scenario on both
backgrounds, with two samples a process.

## Running them

Benchmarks only mean something in a Release build. The commands run from the repository root, and the defaults of the
scripts expect the tools in `build/`.

1. The tools: the driver, the converters and the generator.

```bash
cmake -DCMAKE_BUILD_TYPE=Release -S . -B build
cmake --build build --parallel
```

2. One library per version, into `build-bench/libs`. A spec is `NAME=REV`, where `REV` is a git revision or `.` for
   the working tree, and a bare tag stands for `tag=tag`. `:labels` builds with the engine's counters, `:feed` turns
   the market feed on, and `+PATCH.diff` applies a patch first. These are the libraries of `v3.json`:

```bash
benchmarks/build_libs.sh v2.3.1 v3=. v3-feed=.:feed v3-labels=.:labels
```

3. The inputs. The fetch scripts take a file or a day and a folder; `make_inputs.sh` takes the data folder and the
   output folder, lists every conversion with its rough size and asks before it builds. It skips files that exist.
   It tries every input: a day you have not downloaded ends in an error and a failed exit code, but the others are
   built. The files with the 500 busiest stocks can take up to 10 GB each.

```bash
benchmarks/fetch_itch.sh S120825-v50.txt.gz data/itch-2025-12-08
benchmarks/fetch_tardis.sh BTC-USD 2026-11-01 data/coinbase-btc-2026-11-01
benchmarks/make_inputs.sh data bench-inputs
```

4. A session, from a plan. `--dry-run` prints the run list and runs nothing, `--build` builds the plan's libraries
   first, and `--note` records how quiet the machine was. The results go to `bench-data/<date-time>/`.

```bash
python3 benchmarks/run_session.py benchmarks/plans/v3.json --dry-run
python3 benchmarks/run_session.py benchmarks/plans/v3.json --note "quiet: apps closed"
```

In the plans, `main` is the working tree.

| Plan | What it is for |
|---|---|
| `smoke.json` | A few minutes, two libraries and two rounds on a slice of a day. Checks that everything works |
| `quick.json` | `main` against v2.3.1, check and speed only. A first answer after a change |
| `v3.json` | v2.3.1 against v3 with the feed off and on, every pass on the three real days, and the scenarios |
| `releases.json` | Every release from v1.0.0 to v2.3.1, check and speed only |
| `full.json` | Every release and `main` on every input, the clipped copies included |
| `noise.json` | `main` against a second copy of itself, 12 rounds. Shows how much noise the machine has |
| `window.json` | `main` with windows of 16,384 to 262,144 prices |
| `short.json` | v2.0.0 against `main` on the real days, a generated day and the scenarios |
| `feed.json` | What the order results and the feed cost: v2.3.1, v3 before them, and the working tree with the feed off and on |
| `table-memory.json` | What giving table pages back costs: v2.3.1, v3 before it, and the working tree, every pass on the three real days |
| `patches.json` | `main` against itself with one patch at a time. The patches are not in the repository; `PATCHES` in the plan says where they are |

5. The report. `report.py` writes `verdicts.md`, `health.md`, a causes table per input and the plots into `report/`
   inside the first session folder. Several sessions given together are pooled. `--summary` and `--label` write the
   small summary that is committed in `benchmarks/results/`, `--aa` adds a false-positive check to `health.md`, and
   `plot.py` draws the charts on this page from one or more summaries: each engine's bar comes from the first summary
   that has it. The plots need matplotlib (`pip install -r benchmarks/requirements.txt`).

```bash
python3 benchmarks/report.py bench-data/<session>
python3 benchmarks/report.py bench-data/<session> --summary benchmarks/results/<label>.json --label <label>
python3 benchmarks/plot.py benchmarks/results/releases-2026-12-02.json benchmarks/results/v3.0.0.json \
    --out benchmarks/results
```

`bench-data/`, `bench-inputs/` and the downloaded data are not in git.

## Old results

The Google Benchmark suite that came before this harness was removed in #22. Its results are kept in
[benchmarks/old](../benchmarks/old/README.md). They were measured on synthetic workloads with a different method
and cannot be compared with the numbers on this page.
