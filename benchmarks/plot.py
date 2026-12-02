#!/usr/bin/env python3
"""Draw the charts for the documentation from a committed summary (report.py --summary).

    plot.py SUMMARY [--out DIR] [--base LIB] [--new LIB]

Writes releases.png (time per order on each day, per library) and operations.png (single
operations, base against new). Needs matplotlib.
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

# The days drawn in releases.png, in legend order. The first one is the highlighted series
DAYS = [
    ("itch-2025-nvda.rpl", "NVDA, Nasdaq 2025-12-08"),
    ("itch-2025-qqq.rpl", "QQQ, Nasdaq 2025-12-08"),
    ("cb-2026-11-01-btc.rpl", "BTC-USD, Coinbase 2026-11-01"),
    ("gen-typical-drift0.rpl", "Generated typical day"),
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


def plot_releases(plt, summary: dict, path: str) -> bool:
    libs = library_order(summary)
    figure, ax = plt.subplots(figsize=(8, 4.5))
    report.style_axes(ax)
    drawn = False

    # The highlighted day is drawn last so that it sits on top
    for index, (input_name, label) in reversed(list(enumerate(DAYS))):
        values = medians(summary, input_name, REPLAY, REPLAY_PHASE)
        if not values:
            continue
        drawn = True
        lead = index == 0
        colour = report.SERIES[0] if lead else report.INK_SECONDARY
        width = 2.6 if lead else 1.2
        points = [(position, values[lib]) for position, lib in enumerate(libs) if lib in values]

        # A library that could not run the day leaves a dashed gap
        for (x0, y0), (x1, y1) in zip(points, points[1:]):
            style = "-" if x1 == x0 + 1 else ":"
            ax.plot([x0, x1], [y0, y1], style, color=colour, linewidth=width, alpha=1 if lead else 0.7)
        ax.plot([x for x, _ in points], [y for _, y in points], "o", color=colour, markersize=5 if lead else 3.5,
                markeredgecolor="#ffffff", markeredgewidth=1, label=label, alpha=1 if lead else 0.7)

        if lead:
            first, last = points[0], points[-1]
            for point in (points[0], points[-1]):
                ax.annotate(f"{point[1]:.1f} ns", point, textcoords="offset points", xytext=(0, -16), ha="center",
                            fontsize=8, color=colour)
    if not drawn:
        plt.close(figure)
        return False

    ax.set_xticks(range(len(libs)))
    ax.set_xticklabels(libs)
    ax.text(0.98, 0.66, "Dotted: the releases between could not run that day. Their price\n"
            "array holds every price of the band, and a real day's band is over its limit",
            transform=ax.transAxes, ha="right", va="top", fontsize=7, color=report.INK_SECONDARY)
    ax.set_ylim(bottom=0)
    ax.set_ylabel("time per order (ns, median)")
    ax.set_title("Time per order on a replayed trading day", fontsize=11, loc="left")
    handles, labels = ax.get_legend_handles_labels()
    ax.legend(handles[::-1], labels[::-1], fontsize=8, frameon=False)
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
    parser = ArgumentParser(description="Draw the documentation charts from a summary")
    parser.add_argument("summary", help="a summary written by report.py --summary")
    parser.add_argument("--out", default=".", help="folder for the PNG files")
    parser.add_argument("--base", default="v2.0.0", help="the older library in operations.png")
    parser.add_argument("--new", default=None, help="the newer library in operations.png (default: the last one)")
    args = parser.parse_args()

    plt = report.load_pyplot()
    if plt is None:
        print("ERROR: matplotlib is not installed (pip install -r benchmarks/requirements.txt)", file=sys.stderr)
        return 1
    summary = load_summary(args.summary)
    new = args.new or library_order(summary)[-1]

    os.makedirs(args.out, exist_ok=True)
    charts = [
        ("releases.png", lambda path: plot_releases(plt, summary, path)),
        ("operations.png", lambda path: plot_operations(plt, summary, args.base, new, path)),
    ]
    for name, draw in charts:
        path = os.path.join(args.out, name)
        if draw(path):
            print(f"Wrote: {path}")
        else:
            print(f"Skipped {name}: the summary has none of its data")
    return 0


if __name__ == "__main__":
    sys.exit(main())
