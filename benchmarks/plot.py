#!/usr/bin/env python3
"""Draw the charts for the documentation from the committed summaries (report.py --summary).

    plot.py SUMMARY [SUMMARY ...] [--out DIR] [--base LIB] [--new LIB]

Writes releases.png (time per operation on one real day, per engine, from all the summaries) and
operations.png (single operations, base against new, from the first one). Needs matplotlib.
"""
import json
import math
import os
import sys
from argparse import ArgumentParser

import report

REPLAY = "replay"
REPLAY_PHASE = 0
DO_PHASE = 1

# The engines drawn in releases.png: the library, its release, what holds the orders and the prices, and the
# colour, which is the same for the engines with the same structures
RELEASES_INPUT = "itch-2025-nvda.rpl"
RELEASES_DAY = "NVDA, Nasdaq, 2025-12-08"
ENGINES = [
    ("v1.0.0", "v1.0.0", "sorted maps", report.SERIES[1]),
    ("v2.1.0", "v2.1.0", "order pool, sorted maps", report.SERIES[2]),
    ("v2.3.1", "v2.3.1", "order pool, order table, price window", report.SERIES[0]),
    ("v3", "v3.0.0", "the same, plus the market feed (off here)", report.SERIES[0]),
]

# The operations drawn in operations.png: the scenario variant on the typical book, and its label
OPERATIONS = [
    ("add_join@typical", "Add to a level"),
    ("add_new_level@typical", "Add a new level"),
    ("cancel_head@typical", "Cancel"),
    ("cancel_miss@typical", "Cancel an unknown ID"),
    ("modify_price_new@typical", "Modify the price"),
    ("ioc_best@typical", "IOC at the best price"),
    ("sweep_window_4@typical", "Sweep 4 levels"),
    ("depth_10@typical", "Depth of 10 levels"),
]
OPERATIONS_INPUT = "bg-typical.rpl"


def load_summary(path: str) -> dict:
    with open(path) as file:
        summary = json.load(file)
    if summary.get("schema") != report.SUMMARY_SCHEMA:
        raise ValueError(f"{path}: summary schema {summary.get('schema')}, expected {report.SUMMARY_SCHEMA}")
    return summary


def library_order(summary: dict) -> list[str]:
    """The libraries in the order the plan lists them"""
    return [library["name"] for library in summary["libraries"]]


def medians(summary: dict, input_name: str, variant: str, phase: int) -> dict[str, float]:
    """Median ns per operation of each library that ran this input, variant and phase"""
    return {row["lib"]: row["median_ns_per_op"] for row in summary["speeds"]
            if row["input"] == input_name and row["variant"] == variant and row["phase"] == phase}


def engine_medians(summaries: list[dict]) -> dict[str, float]:
    """Median ns per operation of each library on the releases day, from the first summary that has it"""
    values = {}
    for summary in summaries:
        for lib, ns in medians(summary, RELEASES_INPUT, REPLAY, REPLAY_PHASE).items():
            values.setdefault(lib, ns)
    return values


def plot_releases(plt, summaries: list[dict], path: str) -> bool:
    values = engine_medians(summaries)
    rows = [(release, structures, values[lib], colour) for lib, release, structures, colour in ENGINES if lib in values]
    if not rows:
        return False

    figure, ax = plt.subplots(figsize=(8, 1.2 + 0.6 * len(rows)))
    report.style_axes(ax)
    for position, (release, structures, ns, colour) in enumerate(rows):
        ax.barh(position, ns, height=0.55, color=colour)
        ax.annotate(f"{ns:.1f} ns", (ns, position), textcoords="offset points", xytext=(6, 0), va="center",
                    fontsize=12, fontweight="bold", color=report.INK)
        ax.annotate(release, (0, position), textcoords="offset points", xytext=(-8, 7), ha="right", va="center",
                    fontsize=11, fontweight="bold", color=report.INK)
        ax.annotate(structures, (0, position), textcoords="offset points", xytext=(-8, -7), ha="right", va="center",
                    fontsize=9, color=report.INK_SECONDARY)

    # The bars carry their numbers, so the axes are not needed
    ax.grid(False)
    ax.set_xticks([])
    ax.set_yticks([])
    ax.spines["bottom"].set_visible(False)
    ax.set_xlim(0, max(ns for _, _, ns, _ in rows) * 1.25)
    ax.invert_yaxis()

    first, last = rows[0][2], rows[-1][2]
    figure.suptitle(f"From {first:.0f} ns to {last:.0f} ns per operation on a real trading day", x=0.02, ha="left",
                    fontsize=14, fontweight="bold", color=report.INK)
    figure.supxlabel(f"Median time per operation, {RELEASES_DAY}. Shorter is faster.", x=0.02, ha="left", fontsize=9,
                     color=report.INK_SECONDARY)
    report.finish_figure(plt, figure, path)
    return True


def plot_operations(plt, summary: dict, base: str, new: str, path: str) -> bool:
    rows = []
    for variant, label in OPERATIONS:
        values = medians(summary, OPERATIONS_INPUT, variant, DO_PHASE)
        if base in values and new in values:
            rows.append((label, values[base], values[new]))
    if not rows:
        return False

    figure, ax = plt.subplots(figsize=(8, 1.2 + 0.42 * len(rows)))
    report.style_axes(ax)
    for position, (label, before, after) in enumerate(rows):
        colour = report.STATUS["faster"] if after < before else report.STATUS["slower"]
        ax.plot([before, after], [position, position], color=colour, linewidth=2)
        ax.plot([before], [position], "o", color=report.INK_SECONDARY, markersize=6)
        ax.plot([after], [position], "o", color=colour, markersize=7, markeredgecolor="#ffffff", markeredgewidth=1)
        change = f"{before / after:.1f}x faster" if after < before else f"{(after / before - 1) * 100:.0f}% slower"
        ax.annotate(change, (max(before, after), position), textcoords="offset points", xytext=(8, -3),
                    fontsize=8, color=colour)

    ax.set_xscale("log")
    low = min(min(before, after) for _, before, after in rows)
    high = max(max(before, after) for _, before, after in rows)
    ax.set_xlim(10 ** math.floor(math.log10(low)), high * 4)
    ax.xaxis.set_major_formatter(plt.FuncFormatter(lambda value, _: f"{value:g}"))
    ax.set_yticks(range(len(rows)))
    ax.set_yticklabels([label for label, _, _ in rows], fontsize=8)
    ax.invert_yaxis()
    ax.set_xlabel("time per operation (ns, median, log scale)")
    ax.set_title(f"One operation on a typical book: {base} (grey) against {new}", fontsize=11, loc="left")
    report.finish_figure(plt, figure, path)
    return True


def main() -> int:
    parser = ArgumentParser(description="Draw the documentation charts from the summaries")
    parser.add_argument("summaries", nargs="+", metavar="summary", help="summaries written by report.py --summary")
    parser.add_argument("--out", default=".", help="folder for the PNG files")
    parser.add_argument("--base", default="v2.0.0", help="the older library in operations.png")
    parser.add_argument("--new", default=None, help="the newer library in operations.png (default: the last one)")
    args = parser.parse_args()

    plt = report.load_pyplot()
    if plt is None:
        print("ERROR: matplotlib is not installed (pip install -r benchmarks/requirements.txt)", file=sys.stderr)
        return 1
    summaries = [load_summary(path) for path in args.summaries]
    new = args.new or library_order(summaries[0])[-1]

    os.makedirs(args.out, exist_ok=True)
    charts = [
        ("releases.png", lambda path: plot_releases(plt, summaries, path)),
        ("operations.png", lambda path: plot_operations(plt, summaries[0], args.base, new, path)),
    ]
    for name, draw in charts:
        path = os.path.join(args.out, name)
        if draw(path):
            print(f"Wrote: {path}")
        else:
            print(f"Skipped {name}: the summaries have none of its data")
    return 0


if __name__ == "__main__":
    sys.exit(main())
