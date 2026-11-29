#!/usr/bin/env python3
"""Profile each operation of the book and print where its time goes.

Usage:
    python3 breakdown.py [--driver PATH] [--background FILE] [--seconds N]
                         [--warmup N] [--keep DIRECTORY] [operation ...]

The operations are add_join, cancel_tail, ioc_best, sweep_window_16 and
window_move_1k, which run on the book of the background file, and
replay:<file>, which plays a replay file again and again.

Runs the orderbook_profile driver once per operation, attaches the macOS
`sample` profiler to it, and adds up the samples taken inside the measured
loop by the structure they were spent in and by whether they were spent
allocating or freeing memory.

macOS only: it depends on `sample` and on the format of its report.

What the numbers can and cannot say:
- A sample is one look at the call stack, one per millisecond. A few thousand
  of them give shares that are good to a couple of points, not to the digit.
- In an optimised build the compiler inlines the small structures (the
  bitmap, the queue, the order table) into the book's own functions, so part
  of their work shows up as "book logic". The allocation total is reliable either way, because
  malloc and free are never inlined.
- A replay file has its snapshot loaded again on every pass, and the library
  loads it through the same timed loop, so a short file shows that work too.
- To see which structure asked for each allocation, build the driver with
  inlining disabled (-DCMAKE_CXX_FLAGS=-fno-inline in a separate build
  directory) and pass it with --driver. That build distorts every timing, so
  read only its allocation column.
"""

import re
import subprocess
import sys
import tempfile
import time
from argparse import ArgumentParser
from collections import defaultdict
from pathlib import Path

OPERATIONS = ["add_join", "cancel_tail", "ioc_best", "sweep_window_16", "window_move_1k"]
REPLAY_PREFIX = "replay:"

# Every measured loop is a function whose name starts with this, after its namespaces
TIMED_FUNCTION = re.compile(r"(?:^|::)timed[A-Z]\w*(?:<.*>)?\(")

# Seconds the driver gets to build its book before sampling starts
WARMUP_SECONDS = 1.5

MALLOC_LIBRARY = "libsystem_malloc.dylib"

# One line of the call graph: tree drawing characters, sample count, symbol,
# then optionally the library, the offsets and the addresses.
CALL_GRAPH_LINE = re.compile(
    r"^([ +!:|]*)(\d+) (.+?)(?:  \(in ([^)]+)\))?(?:\s+\+ [\d,.]+)?(?:\s+\[[^\]]*\])?\s*$"
)

INDEX = "Window / SideIndex / Bitmap"
PRICE_LEVELS = "PriceLevels maps (std::__tree)"
NODE_POOL = "NodePool (map nodes)"
SLOT_POOL = "Pool (order slots)"
ORDER_TABLE = "OrderTable (ID lookup)"
ORDER_QUEUE = "OrderQueue (level lists)"
TRADE_LIST = "trades vector"
BOOK_LOGIC = "book logic"
LOOP = "measured loop itself (adapter)"
OTHER = "other"

MAP_PREFIXES = ("std::__tree", "std::map", "std::__map", "void std::__tree")
TRADE_PREFIXES = ("orderbook::OrderResult", "orderbook::Trade")


class Frame:
    """One node of the call graph: a function reached through a given path."""

    def __init__(self, depth, count, symbol, library, parent):
        self.depth = depth
        self.count = count
        self.symbol = symbol
        self.library = library
        self.parent = parent
        self.children = []

    def own_samples(self):
        """Return the samples taken in this function itself, not in what it called."""
        return self.count - sum(child.count for child in self.children)


def parse_call_graph(report_path):
    """Return every frame of the call graph in a `sample` report."""
    frames, open_frames, in_call_graph = [], [], False

    with open(report_path) as report:
        for line in report:
            if line.startswith("Call graph:"):
                in_call_graph = True
                continue
            if not in_call_graph:
                continue
            if line.startswith("Total number in stack"):
                break

            match = CALL_GRAPH_LINE.match(line.rstrip("\n"))
            if match is None:
                continue

            # The width of the tree drawing is the depth of the frame
            depth = len(match.group(1))
            while open_frames and open_frames[-1].depth >= depth:
                open_frames.pop()

            parent = open_frames[-1] if open_frames else None
            frame = Frame(depth, int(match.group(2)), match.group(3), match.group(4) or "", parent)
            if parent is not None:
                parent.children.append(frame)

            open_frames.append(frame)
            frames.append(frame)

    return frames


def structure_of(symbol):
    """Return the structure a function belongs to, or None if its name does not say."""
    if symbol.startswith(MAP_PREFIXES) or "__tree_" in symbol:
        return PRICE_LEVELS
    if symbol.startswith("std::") and "orderbook::Trade" in symbol:
        return TRADE_LIST
    if symbol.startswith(TRADE_PREFIXES):
        return TRADE_LIST
    if symbol.startswith(("orderbook::detail::NodePool", "orderbook::detail::NodeAllocator")):
        return NODE_POOL
    if symbol.startswith("orderbook::detail::Pool"):
        return SLOT_POOL
    if symbol.startswith("orderbook::detail::OrderTable"):
        return ORDER_TABLE
    if symbol.startswith(("orderbook::detail::OrderQueue", "orderbook::detail::LevelData", "orderbook::detail::OrderNode")):
        return ORDER_QUEUE
    if symbol.startswith(("orderbook::detail::Window", "orderbook::detail::SideIndex", "orderbook::detail::Bitmap")):
        return INDEX
    if symbol.startswith("orderbook::"):
        return BOOK_LOGIC
    return None


def is_allocation(frame):
    return (
        frame.library == MALLOC_LIBRARY
        or "operator new" in frame.symbol
        or "operator delete" in frame.symbol
    )


def classify(frame, root):
    """Return (structure, is_allocating) for a frame, read from the path that leads to it."""
    structure, allocating = None, False

    # Walk up to the measured loop: the nearest caller that names a structure
    # owns the samples, and any allocator frame on the way marks them
    current = frame
    while current is not root.parent:
        if is_allocation(current):
            allocating = True
        if structure is None:
            structure = structure_of(current.symbol)
        current = current.parent

    # Samples in the timed function itself are the adapter and the sums the loop keeps
    if frame is root:
        return LOOP, allocating

    # An allocator call that no structure claims is made by the loop itself: the adapter builds
    # the result from the engine's OrderResult and frees its trades vector there
    if structure is None and allocating:
        structure = TRADE_LIST

    return structure or OTHER, allocating


def find_timed_roots(frames):
    """Return the outermost frames of the measured loops."""
    roots = []
    for frame in frames:
        if not TIMED_FUNCTION.search(frame.symbol):
            continue
        if frame.parent is not None and TIMED_FUNCTION.search(frame.parent.symbol):
            continue
        roots.append(frame)
    return roots


def break_down(report_path):
    """Return ({structure: [working, allocating]}, total) for the samples inside the measured loops."""
    shares = defaultdict(lambda: [0, 0])
    total = 0

    for root in find_timed_roots(parse_call_graph(report_path)):
        pending = [root]
        while pending:
            frame = pending.pop()
            pending.extend(frame.children)

            samples = frame.own_samples()
            if samples <= 0:
                continue

            structure, allocating = classify(frame, root)
            shares[structure][1 if allocating else 0] += samples
            total += samples

    return shares, total


def driver_arguments(operation, background):
    """Return the driver arguments (operation and input) for an operation of breakdown.py."""
    if operation.startswith(REPLAY_PREFIX):
        return ["replay", "--input", operation[len(REPLAY_PREFIX):]]
    return [operation, "--input", str(background)]


def record(driver, operation, background, seconds, warmup, report_path):
    """Run the driver for one operation and sample it into report_path."""
    run_seconds = warmup + seconds + 1
    name, *options = driver_arguments(operation, background)
    process = subprocess.Popen([str(driver), name, str(run_seconds), *options], stdout=subprocess.DEVNULL)

    time.sleep(warmup)
    subprocess.run(
        ["sample", str(process.pid), str(seconds), "-file", str(report_path)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=True,
    )
    process.wait()


def print_breakdown(operation, shares, total):
    allocating_total = sum(allocating for _, allocating in shares.values())

    print(f"\n{operation}: {total} samples, {100 * allocating_total / total:.1f}% allocating or freeing")
    print(f"  {'structure':<34}{'total':>8}{'working':>10}{'alloc/free':>12}")

    by_size = sorted(shares.items(), key=lambda item: -sum(item[1]))
    for structure, (working, allocating) in by_size:
        print(
            f"  {structure:<34}"
            f"{100 * (working + allocating) / total:>7.1f}%"
            f"{100 * working / total:>9.1f}%"
            f"{100 * allocating / total:>11.1f}%"
        )


def is_operation(text):
    return text in OPERATIONS or text.startswith(REPLAY_PREFIX)


def main():
    here = Path(__file__).parent
    root = here.parent.parent
    default_driver = root / "build" / "benchmarks" / "profile" / "orderbook_profile"
    default_background = root / "bench-inputs" / "bg-typical.rpl"

    parser = ArgumentParser(description="Profile each operation of the book and print where its time goes.")
    parser.add_argument("operations", nargs="*", help=f"{', '.join(OPERATIONS)} or replay:<file> (default: the five operations)")
    parser.add_argument("--driver", type=Path, default=default_driver, help="path to the orderbook_profile executable")
    parser.add_argument("--background", type=Path, default=default_background, help="replay file with the background book")
    parser.add_argument("--seconds", type=int, default=5, help="how long to sample each operation")
    parser.add_argument("--warmup", type=float, default=WARMUP_SECONDS, help="seconds the driver gets to load its input before sampling")
    parser.add_argument("--keep", type=Path, help="directory to keep the raw sample reports in")
    args = parser.parse_args()

    for operation in args.operations:
        if not is_operation(operation):
            parser.error(f"unknown operation '{operation}'")

    if sys.platform != "darwin":
        sys.exit("error: this script needs the macOS `sample` profiler")
    if not args.driver.exists():
        sys.exit(f"error: {args.driver} not found.\nBuild it with:\n  cmake --build build --target orderbook_profile")

    operations = args.operations or OPERATIONS
    if any(operation in OPERATIONS for operation in operations) and not args.background.exists():
        sys.exit(f"error: background file {args.background} not found (use --background)")

    with tempfile.TemporaryDirectory() as temporary_directory:
        report_directory = args.keep or Path(temporary_directory)
        report_directory.mkdir(parents=True, exist_ok=True)

        for operation in operations:
            report_path = report_directory / (re.sub(r"[^\w.-]", "_", operation) + ".txt")
            record(args.driver, operation, args.background, args.seconds, args.warmup, report_path)

            shares, total = break_down(report_path)
            if total == 0:
                print(f"warning: no samples inside the measured loop of {operation}", file=sys.stderr)
                continue

            print_breakdown(operation, shares, total)


if __name__ == "__main__":
    main()
