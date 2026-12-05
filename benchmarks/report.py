#!/usr/bin/env python3
"""Turn benchmark session folders into verdicts, health notes, cause tables, plots and a summary.

    report.py SESSION... [--out DIR] [--summary benchmarks/results/LABEL.json --label LABEL] [--aa]
"""
import csv
import json
import math
import os
import random
import re
import statistics
import sys
from argparse import ArgumentParser
from collections import Counter, defaultdict
from dataclasses import dataclass

# Verdict thresholds on the ratio new/base
SLOWER_ABOVE = 1.01
FASTER_BELOW = 0.99
# Below 6 rounds the sign-test interval cannot reach 95% coverage, so there is no verdict yet
MIN_ROUNDS = 6
WORDS = {
    "slower": "slower",
    "faster": "faster",
    "run more": "run more",
    "equal": "equal within noise",
}
VERDICT_RANK = {"slower": 0, "run more": 1, "equal": 2, "faster": 3}

# Label bits written by the label build, lowest bit first
LABEL_BITS = [
    "allocation",
    "window move",
    "map level created",
    "pool chunk",
    "node chunk",
    "table page or move",
    "trades >= 1",
    "trades >= 2",
]
KIND_NAMES = ["add", "cancel", "modify_keep", "modify_move", "ioc"]
PERCENTILES = ["p50", "p90", "p99", "p999", "p9999", "max"]
PHASE_NAMES = {1: "do", 2: "undo"}
CALIBRATION = "calibration"
DEFAULT_E_CORES = {0, 1, 2, 3}
SUMMARY_SCHEMA = 1

# Categorical palette in fixed order (light surface) and text inks
SERIES = ["#257de0", "#f47230", "#00b894", "#f2a600", "#ee7fac", "#008a17", "#6a4ce2", "#ec4647"]
STATUS = {"slower": "#dc3c3d", "faster": "#0aac23", "run more": "#fbb315", "equal": "#666666"}
INK = "#191919"
INK_SECONDARY = "#666666"
GRID = "#efefef"

# --------------------------
# Statistics
# --------------------------


def sign_ci(logs: list[float], z: float = 1.96) -> tuple[float, float, float]:
    """Median of log ratios with a distribution-free interval from order statistics, as ratios."""
    ordered = sorted(logs)
    n = len(ordered)
    k = max(0, int(math.floor((n - z * math.sqrt(n)) / 2)))
    return math.exp(statistics.median(ordered)), math.exp(ordered[k]), math.exp(ordered[n - 1 - k])


def verdict(lo: float, hi: float) -> str:
    """Verdict word for the interval of a ratio new/base."""
    if lo > SLOWER_ABOVE:
        return "slower"
    if hi < FASTER_BELOW:
        return "faster"
    if lo <= SLOWER_ABOVE <= hi or lo <= FASTER_BELOW <= hi:
        return "run more"
    return "equal"


def percent(ratio: float) -> str:
    return f"{(ratio - 1) * 100:+.1f}%"


def false_positives(values: list[float], n: int, thresholds: list[float], trials: int = 1000,
                    seed: int = 1) -> dict[float, float]:
    """Split A/A values at random into two groups of n; flag when the interval excludes 1 and |ratio - 1| > T."""
    rng = random.Random(seed)
    flagged = {threshold: 0 for threshold in thresholds}
    values = list(values)
    for _ in range(trials):
        rng.shuffle(values)
        logs = [math.log(second / first) for first, second in zip(values[:n], values[n:2 * n])]
        ratio, lo, hi = sign_ci(logs)
        for threshold in thresholds:
            if (lo > 1 or hi < 1) and abs(ratio - 1) > threshold:
                flagged[threshold] += 1
    return {threshold: count / trials for threshold, count in flagged.items()}


def is_disturbed(sample: dict, e_cores: set[int] = DEFAULT_E_CORES) -> bool:
    """A sample lost time or ran on an efficiency core."""
    if sample["pcycles"] < sample["cycles"]:
        return True
    if sample["ns"] > 0 and sample["cpu_ns"] / sample["ns"] < 0.99:
        return True
    return int(sample["cpu0"]) in e_cores or int(sample["cpu1"]) in e_cores


def geometric_mean_log(values: list[float]) -> float:
    return sum(math.log(value) for value in values) / len(values)


# --------------------------
# Loading
# --------------------------

RUN_NUMBERS = ["round", "slot", "window", "pid", "seconds", "exit_code", "ops", "mismatches", "peak_footprint_mb",
               "new_calls", "new_bytes", "user_s", "system_s", "cycles", "pcycles", "instructions"]
SAMPLE_NUMBERS = ["phase", "sample", "first_op", "ops", "ticks", "ns", "ns_per_op", "cycles", "pcycles",
                  "instructions", "cpu_ns", "cpu0", "cpu1", "new_calls", "new_bytes"]


def to_number(text: str) -> float:
    try:
        return float(text)
    except ValueError:
        return 0.0


def read_table(path: str, numbers: list[str]) -> list[dict]:
    rows = []
    with open(path, newline="") as file:
        for row in csv.DictReader(file):
            for column in numbers:
                if column in row:
                    row[column] = to_number(row[column])
            rows.append(row)
    return rows


@dataclass
class Session:
    index: int
    path: str
    name: str
    meta: dict
    runs: list[dict]
    samples: dict[str, list[dict]]  # by run_id

    def libs(self) -> list[str]:
        """Library names in the order the session lists them, then in the order they first ran."""
        names = [entry["name"] for entry in self.meta.get("libs", self.meta.get("libraries", []))
                 if isinstance(entry, dict) and "name" in entry]
        for run in self.runs:
            if run["lib"] not in names:
                names.append(run["lib"])
        return names

    def e_cores(self) -> set[int]:
        machine = self.meta.get("machine", {})
        if isinstance(machine, dict) and "e_cores" in machine:
            return {int(core) for core in machine["e_cores"]}
        return DEFAULT_E_CORES

    def pairs(self) -> list[tuple[str, str]]:
        """Comparisons (base, new): the plan's own, else each library against the previous one."""
        plan = self.meta.get("plan")
        if isinstance(plan, dict) and plan.get("compare"):
            return [(item["base"], item["new"]) if isinstance(item, dict) else (item[0], item[1])
                    for item in plan["compare"]]
        libs = [lib for lib in self.libs() if any(run["lib"] == lib for run in self.runs)]
        return list(zip(libs, libs[1:]))


def load_session(path: str, index: int) -> Session:
    with open(os.path.join(path, "session.json")) as file:
        meta = json.load(file)
    runs = read_table(os.path.join(path, "runs.csv"), RUN_NUMBERS)
    samples = defaultdict(list)
    for sample in read_table(os.path.join(path, "samples.csv"), SAMPLE_NUMBERS):
        samples[sample["run_id"]].append(sample)
    return Session(index, path, os.path.basename(os.path.normpath(path)), meta, runs, dict(samples))


# --------------------------
# Processes and comparisons
# --------------------------


@dataclass
class Process:
    session: int
    round: int
    lib: str
    run_id: str
    start: str
    median: float
    instructions_per_op: float
    samples: int


def key_label(key: tuple[str, str, int]) -> str:
    _, variant, phase = key
    return f"{variant} {PHASE_NAMES[phase]}" if phase in PHASE_NAMES else variant


def collect(sessions: list[Session], drop_disturbed: bool = False) -> dict[tuple[str, str, int], list[Process]]:
    """Process medians (median ns/op over a run's samples) by (input, variant, phase)."""
    found = defaultdict(list)
    for session in sessions:
        e_cores = session.e_cores()
        for run in session.runs:
            if run["mode"] != "speed" or run["exit_code"] != 0:
                continue
            groups = defaultdict(list)
            for sample in session.samples.get(run["run_id"], []):
                if drop_disturbed and is_disturbed(sample, e_cores):
                    continue
                groups[(sample["input"], sample["variant"], int(sample["phase"]))].append(sample)
            for key, samples in groups.items():
                ops = sum(sample["ops"] for sample in samples)
                instructions = sum(sample["instructions"] for sample in samples)
                found[key].append(Process(
                    session.index, int(run["round"]), run["lib"], run["run_id"], run["start_utc"],
                    statistics.median(sample["ns_per_op"] for sample in samples),
                    instructions / ops if ops else 0.0, len(samples),
                ))
    return dict(found)


def paired_logs(processes: list[Process], base: str, new: str) -> list[float]:
    """Per round: log of the geometric mean of the new library's processes minus the base's."""
    by_round = defaultdict(lambda: defaultdict(list))
    for process in processes:
        by_round[(process.session, process.round)][process.lib].append(process.median)
    logs = []
    for libs in by_round.values():
        if libs.get(base) and libs.get(new):
            logs.append(geometric_mean_log(libs[new]) - geometric_mean_log(libs[base]))
    return logs


@dataclass
class Comparison:
    key: tuple[str, str, int]
    base: str
    new: str
    rounds: int
    ratio: float
    lo: float
    hi: float
    verdict: str
    base_ns: float  # median ns/op of the base library

    def cell(self) -> str:
        return f"{percent(self.ratio)} {WORDS[self.verdict]}"

    def interval(self) -> str:
        return f"{percent(self.lo)} .. {percent(self.hi)}"


def compare_all(sessions: list[Session], drop_disturbed: bool = False) -> list[Comparison]:
    pairs = []
    for session in sessions:
        for pair in session.pairs():
            if pair not in pairs:
                pairs.append(pair)

    found = []
    for key, processes in sorted(collect(sessions, drop_disturbed).items()):
        if key[1] == CALIBRATION:
            continue
        for base, new in pairs:
            logs = paired_logs(processes, base, new)
            if not logs:
                continue
            ratio, lo, hi = sign_ci(logs)
            base_times = [process.median for process in processes if process.lib == base]
            found.append(Comparison(key, base, new, len(logs), ratio, lo, hi,
                                    verdict(lo, hi) if len(logs) >= MIN_ROUNDS else "run more",
                                    statistics.median(base_times)))
    return found


def order_comparisons(comparisons: list[Comparison]) -> list[Comparison]:
    """Slower first, then run more, equal, faster; the biggest ratio first inside each group."""
    return sorted(comparisons, key=lambda item: (VERDICT_RANK[item.verdict], -item.ratio, item.key))


# --------------------------
# Text outputs
# --------------------------


def table(header: list[str], rows: list[list[str]]) -> str:
    lines = ["| " + " | ".join(header) + " |", "|" + "---|" * len(header)]
    lines += ["| " + " | ".join(row) + " |" for row in rows]
    return "\n".join(lines)


def build_verdicts(sessions: list[Session]) -> str:
    everything = compare_all(sessions)
    clean = {(item.key, item.base, item.new): item for item in compare_all(sessions, drop_disturbed=True)}

    lines = [f"# Verdicts: {', '.join(session.name for session in sessions)}", ""]
    lines += [
        "Ratio is new / base, so +3.1% slower means the new library takes 3.1% more time per operation.",
        f"Slower: the interval is above {percent(SLOWER_ABOVE)}. Faster: below {percent(FASTER_BELOW)}.",
        "Run more: the interval still contains one of those limits. Equal within noise: it sits between them.",
        "The second block repeats the comparison with the disturbed samples left out.",
        "",
    ]

    slower = [item for item in order_comparisons(everything) if item.verdict == "slower"]
    lines += [f"## Slower ({len(slower)})", ""]
    if slower:
        rows = [[item.key[0], key_label(item.key), f"{item.base} -> {item.new}", item.cell(), item.interval()]
                for item in slower]
        lines += [table(["input", "variant", "comparison", "change", "95% interval"], rows), ""]
    else:
        lines += ["Nothing is slower.", ""]

    inputs = sorted({item.key[0] for item in everything})
    for input_name in inputs:
        lines += [f"## {input_name}", ""]
        rows = []
        for item in order_comparisons([item for item in everything if item.key[0] == input_name]):
            other = clean.get((item.key, item.base, item.new))
            rows.append([
                key_label(item.key), f"{item.base} -> {item.new}", f"{item.base_ns:.3f}", item.cell(),
                item.interval(), str(item.rounds),
                f"{other.cell()} ({other.interval()})" if other else "no samples left",
            ])
        lines += [table(["variant", "comparison", "base ns/op", "change", "95% interval", "rounds",
                         "without disturbed"], rows), ""]
    if not inputs:
        lines.append("No paired speed rounds found.")
    return "\n".join(lines) + "\n"


def cv(values: list[float]) -> float:
    if len(values) < 2:
        return 0.0
    return statistics.stdev(values) / statistics.mean(values)


def drift(values: list[float]) -> float:
    """Median of the second half over the median of the first half, as a ratio."""
    half = len(values) // 2
    if half == 0:
        return 1.0
    return statistics.median(values[half:]) / statistics.median(values[:half])


def build_health(sessions: list[Session], aa: bool) -> str:
    lines = ["# Health", ""]

    for session in sessions:
        lines += [f"## Session {session.name}", ""]
        for field in ["plan", "seed", "machine", "checklist"]:
            if field in session.meta:
                text = json.dumps(session.meta[field], sort_keys=True)
                lines.append(f"- {field}: {text}")
        lines.append("")

        rows = []
        for lib in session.libs():
            runs = [run for run in session.runs if run["lib"] == lib]
            if not runs:
                continue
            failed = [run for run in runs if run["exit_code"] not in (0, 10)]
            skipped = sorted({run.get("reason", "") for run in runs if run["exit_code"] == 10})
            bad_checksums = [run for run in runs if run.get("checksum_ok", "1") in ("0", "false", "False")]
            samples = [sample for run in runs for sample in session.samples.get(run["run_id"], [])]
            disturbed = sum(is_disturbed(sample, session.e_cores()) for sample in samples)
            rows.append([lib, str(len(runs)), str(len(failed)), str(sum(run["exit_code"] == 10 for run in runs)),
                         "; ".join(skipped), str(len(bad_checksums)),
                         f"{disturbed}/{len(samples)}"])
        lines += [table(["library", "runs", "failed", "skipped", "skip reasons", "bad checksums", "disturbed samples"],
                        rows), ""]

    lines += ["## Calibration loop", "",
              "The same fixed chain runs first in every process, so its spread is the noise of the machine.", ""]
    rows = []
    calibration = [(key, processes) for key, processes in collect(sessions).items() if key[1] == CALIBRATION]
    for lib in sorted({process.lib for _, processes in calibration for process in processes}):
        processes = sorted((process for _, group in calibration for process in group if process.lib == lib),
                           key=lambda process: process.start)
        values = [process.median for process in processes]
        rows.append([lib, str(len(values)), f"{statistics.median(values):.4f}", f"{cv(values) * 100:.2f}%",
                     percent(drift(values))])
    lines += [table(["library", "processes", "median ns/op", "CV between processes", "drift (2nd half / 1st half)"],
                    rows), ""]

    lines += ["## Instructions per operation", "",
              "Median over processes. Equal libraries should agree; a difference is a difference in work.", ""]
    rows = []
    found = collect(sessions)
    for key in sorted(found):
        if key[1] == CALIBRATION:
            continue
        per_lib = defaultdict(list)
        for process in found[key]:
            per_lib[process.lib].append(process.instructions_per_op)
        if not any(per_lib.values()) or not any(statistics.median(values) for values in per_lib.values()):
            continue
        cells = [f"{lib} {statistics.median(values):.2f}" for lib, values in per_lib.items()]
        rows.append([key[0], key_label(key), ", ".join(cells)])
    lines += [table(["input", "variant", "instructions per op"], rows), ""]

    if aa:
        lines += ["## A/A false positives", "",
                  "Process medians of one library are split at random into two groups. The test flags when the "
                  "interval excludes 1 and the change is above T. 1,000 trials.", ""]
        rows = []
        for key in sorted(found):
            if key[1] == CALIBRATION:
                continue
            per_lib = defaultdict(list)
            for process in found[key]:
                per_lib[process.lib].append(process.median)
            for lib, values in per_lib.items():
                n = min(12, len(values) // 2)
                if n < 3:
                    continue
                rate = false_positives(values, n, [0, 0.01, 0.02])
                rows.append([key[0], key_label(key), lib, str(n), f"{rate[0] * 100:.1f}%",
                             f"{rate[0.01] * 100:.1f}%", f"{rate[0.02] * 100:.1f}%"])
        lines += [table(["input", "variant", "library", "n", "T = 0", "T = 1%", "T = 2%"], rows), ""]
    return "\n".join(lines) + "\n"


# --------------------------
# Latency causes
# --------------------------


def join_slow_labels(slow_rows: list[dict], labels: bytes) -> list[tuple[dict, int]]:
    """Pair each slow row with the label byte of its operation; a missing byte reads as 0."""
    joined = []
    for row in slow_rows:
        index = int(row["index"])
        joined.append((row, labels[index] if 0 <= index < len(labels) else 0))
    return joined


def read_dict_rows(path: str) -> list[dict]:
    with open(path, newline="") as file:
        return list(csv.DictReader(file))


def kind_name(kind: str) -> str:
    return KIND_NAMES[int(kind)] if kind.isdigit() and int(kind) < len(KIND_NAMES) else kind


def run_files(session: Session, folder: str, run_id: str, suffix: str) -> str | None:
    path = os.path.join(session.path, folder, run_id + suffix)
    return path if os.path.exists(path) else None


def build_causes(sessions: list[Session]) -> dict[str, str]:
    """One markdown text per input that has latency runs."""
    texts = {}
    inputs = sorted({run["input"] for session in sessions for run in session.runs if run["mode"] == "latency"})
    for input_name in inputs:
        # The label bytes belong to the stream, so any labels run of this input will do
        labels = None
        for session in sessions:
            for run in session.runs:
                path = run_files(session, "labels", run["run_id"], ".u8")
                if run["mode"] == "labels" and run["input"] == input_name and path:
                    with open(path, "rb") as file:
                        labels = file.read()
        lines = [f"# Causes of the slowest operations: {input_name}", "",
                 "The slowest 0.1% per kind, joined with the label of the operation. Share of all is the share of "
                 "every timed operation with that label, so a cause is interesting when its share of slow is "
                 "far above its share of all.", ""]
        if labels is None:
            lines += ["No labels run for this input, so only the allocation bit of the latency run is shown.", ""]
        everything = Counter(labels) if labels else Counter()

        for session in sessions:
            for run in session.runs:
                if run["mode"] != "latency" or run["input"] != input_name or run["exit_code"] != 0:
                    continue
                path = run_files(session, "latency", run["run_id"], ".slow.csv")
                if path is None:
                    continue
                slow = read_dict_rows(path)
                recurring = [row for row in slow if row["recurs"] in ("1", "true", "True")]
                lines += [f"## {run['lib']} ({run['run_id']})", "",
                          f"{len(slow)} slow rows, {len(recurring)} slower than the p99.9 of their kind in both "
                          f"repeats.", ""]

                rows = []
                if labels is not None:
                    joined = join_slow_labels(slow, labels)
                    recurring_joined = join_slow_labels(recurring, labels)
                    total = sum(everything.values())
                    for bit, name in enumerate(LABEL_BITS):
                        mask = 1 << bit
                        slow_count = sum(1 for _, byte in joined if byte & mask)
                        recurring_count = sum(1 for _, byte in recurring_joined if byte & mask)
                        all_count = sum(count for byte, count in everything.items() if byte & mask)
                        rows.append([name, str(slow_count), share(slow_count, len(joined)),
                                     str(recurring_count), share(recurring_count, len(recurring_joined)),
                                     share(all_count, total)])
                    plain = sum(1 for _, byte in joined if byte == 0)
                    plain_recurring = sum(1 for _, byte in recurring_joined if byte == 0)
                    plain_all = everything.get(0, 0)
                    rows.append(["no label bit", str(plain), share(plain, len(joined)), str(plain_recurring),
                                 share(plain_recurring, len(recurring_joined)), share(plain_all, total)])
                else:
                    alloc = sum(1 for row in slow if row["alloc"] in ("1", "true", "True"))
                    alloc_recurring = sum(1 for row in recurring if row["alloc"] in ("1", "true", "True"))
                    rows.append(["allocation", str(alloc), share(alloc, len(slow)), str(alloc_recurring),
                                 share(alloc_recurring, len(recurring)), "n/a"])
                lines += [table(["label", "slow", "share of slow", "recurring", "share of recurring", "share of all"],
                                rows), ""]

                by_kind = Counter(kind_name(row["kind"]) for row in slow)
                lines += ["By kind: " + ", ".join(f"{name} {count}" for name, count in sorted(by_kind.items())), ""]
        texts[input_name] = "\n".join(lines) + "\n"
    return texts


def share(count: int, total: int) -> str:
    return f"{count / total * 100:.1f}%" if total else "n/a"


# --------------------------
# Summary
# --------------------------


def build_summary(sessions: list[Session], label: str) -> dict:
    comparisons = order_comparisons(compare_all(sessions))
    clean = {(item.key, item.base, item.new): item for item in compare_all(sessions, drop_disturbed=True)}
    first = sessions[0].meta

    rows = []
    for item in comparisons:
        other = clean.get((item.key, item.base, item.new))
        rows.append({
            "input": item.key[0], "variant": item.key[1], "phase": item.key[2],
            "base": item.base, "new": item.new, "rounds": item.rounds, "base_ns_per_op": item.base_ns,
            "ratio": item.ratio, "lo": item.lo, "hi": item.hi, "verdict": item.verdict,
            "without_disturbed": None if other is None else
            {"ratio": other.ratio, "lo": other.lo, "hi": other.hi, "verdict": other.verdict},
        })

    speeds = []
    for key, processes in sorted(collect(sessions).items()):
        if key[1] == CALIBRATION:
            continue
        for lib in sorted({process.lib for process in processes}):
            values = [process.median for process in processes if process.lib == lib]
            speeds.append({"input": key[0], "variant": key[1], "phase": key[2], "lib": lib,
                           "processes": len(values), "median_ns_per_op": statistics.median(values)})

    return {
        "schema": SUMMARY_SCHEMA,
        "label": label,
        "sessions": [session.name for session in sessions],
        "machine": first.get("machine"),
        "libraries": first.get("libs", first.get("libraries")),
        "comparisons": rows,
        "speeds": speeds,
    }


# --------------------------
# Plots
# --------------------------


def load_pyplot():
    """Return matplotlib.pyplot, or None when matplotlib is not installed."""
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        return None
    return plt


def style_axes(ax) -> None:
    ax.set_facecolor("#ffffff")
    ax.grid(True, color=GRID, linewidth=0.8)
    ax.set_axisbelow(True)
    for side in ["top", "right"]:
        ax.spines[side].set_visible(False)
    for side in ["left", "bottom"]:
        ax.spines[side].set_color(INK_SECONDARY)
    ax.tick_params(colors=INK_SECONDARY, labelsize=8)
    ax.xaxis.label.set_color(INK_SECONDARY)
    ax.yaxis.label.set_color(INK_SECONDARY)
    ax.title.set_color(INK)


def finish_figure(plt, figure, path: str) -> None:
    figure.patch.set_facecolor("#ffffff")
    figure.tight_layout()
    figure.savefig(path, dpi=130, facecolor="#ffffff")
    plt.close(figure)


def lib_colors(libs: list[str]) -> dict[str, str]:
    """Colour follows the library, in session order, never cycled past the palette."""
    return {lib: SERIES[index % len(SERIES)] for index, lib in enumerate(libs)}


def all_libs(sessions: list[Session]) -> list[str]:
    libs = []
    for session in sessions:
        libs += [lib for lib in session.libs() if lib not in libs]
    return libs


def plot_scenarios(plt, sessions: list[Session], path: str) -> bool:
    comparisons = order_comparisons(compare_all(sessions))
    if not comparisons:
        return False
    pairs = sorted({(item.base, item.new) for item in comparisons})
    figure, axes = plt.subplots(len(pairs), 1, squeeze=False,
                                figsize=(8, 1.5 + 0.22 * len(comparisons) + 0.6 * len(pairs)))
    seen = set()
    for ax, (base, new) in zip(axes[:, 0], pairs):
        rows = [item for item in comparisons if (item.base, item.new) == (base, new)]
        style_axes(ax)
        for position, item in enumerate(rows):
            colour = STATUS[item.verdict]
            seen.add(item.verdict)
            ax.plot([(item.lo - 1) * 100, (item.hi - 1) * 100], [position, position], color=colour, linewidth=2)
            ax.plot([(item.ratio - 1) * 100], [position], "o", color=colour, markersize=5,
                    markeredgecolor="#ffffff", markeredgewidth=1.2)
        ax.axvline(0, color=INK_SECONDARY, linewidth=1)
        ax.set_yticks(range(len(rows)))
        ax.set_yticklabels([f"{item.key[0]} / {key_label(item.key)}" for item in rows], fontsize=7)
        ax.invert_yaxis()
        ax.set_xlabel("change in time per operation (%)")
        ax.set_title(f"{new} against {base}", fontsize=10, loc="left")
    handles = [plt.Line2D([0], [0], marker="o", color=STATUS[word], linestyle="", label=WORDS[word])
               for word in VERDICT_RANK if word in seen]
    figure.legend(handles=handles, loc="lower right", fontsize=8, frameon=False)
    finish_figure(plt, figure, path)
    return True


def plot_speed_day(plt, sessions: list[Session], input_name: str, path: str) -> bool:
    """Every process median over its own key median, in the order the processes ran."""
    found = {key: processes for key, processes in collect(sessions).items()
             if key[0] == input_name and key[1] != CALIBRATION}
    points = defaultdict(list)
    for processes in found.values():
        centre = statistics.median(process.median for process in processes)
        for process in processes:
            points[process.lib].append((process.start, process.median / centre))
    if not points:
        return False
    libs = [lib for lib in all_libs(sessions) if lib in points]
    colours = lib_colors(all_libs(sessions))
    figure, ax = plt.subplots(figsize=(8, 3.6))
    style_axes(ax)
    order = {start: number for number, start in enumerate(sorted({start for lib in points.values()
                                                                    for start, _ in lib}))}
    for lib in libs:
        ax.plot([order[start] for start, _ in points[lib]], [(value - 1) * 100 for _, value in points[lib]],
                "o", color=colours[lib], markersize=3, markeredgecolor="#ffffff", markeredgewidth=0.5, label=lib)
    ax.axhline(0, color=INK_SECONDARY, linewidth=1)
    ax.set_xlabel("process, in the order they ran")
    ax.set_ylabel("time per op vs its variant median (%)")
    ax.set_title(f"Speed over the session: {input_name}", fontsize=10, loc="left")
    if len(libs) > 1:
        ax.legend(fontsize=8, frameon=False)
    finish_figure(plt, figure, path)
    return True


def plot_window(plt, sessions: list[Session], path: str) -> bool:
    """Libraries named name@N: time per op against the window N, one thin line per variant."""
    pattern = re.compile(r"^(.*)@(\d+)$")
    by_name = defaultdict(lambda: defaultdict(lambda: defaultdict(list)))  # name -> key -> window -> medians
    for key, processes in collect(sessions).items():
        if key[1] == CALIBRATION:
            continue
        for process in processes:
            match = pattern.match(process.lib)
            if match:
                by_name[match.group(1)][key][int(match.group(2))].append(process.median)
    by_name = {name: keys for name, keys in by_name.items() if any(len(windows) > 1 for windows in keys.values())}
    if not by_name:
        return False

    figure, axes = plt.subplots(len(by_name), 1, squeeze=False, figsize=(7, 3.2 * len(by_name)))
    for ax, (name, keys) in zip(axes[:, 0], sorted(by_name.items())):
        style_axes(ax)
        for windows in keys.values():
            sizes = sorted(windows)
            smallest = statistics.median(windows[sizes[0]])
            ax.plot(sizes, [statistics.median(windows[size]) / smallest for size in sizes],
                    color=SERIES[0], linewidth=1, alpha=0.5)
        ax.set_xscale("log", base=2)
        ax.set_xlabel("window (prices)")
        ax.set_ylabel("time per op vs the smallest window")
        ax.set_title(f"{name}: one line per variant", fontsize=10, loc="left")
    finish_figure(plt, figure, path)
    return True


def read_numbers(path: str, columns: list[str]) -> dict[str, list[float]]:
    found = {column: [] for column in columns}
    for row in read_dict_rows(path):
        for column in columns:
            found[column].append(to_number(row.get(column, "")))
    return found


def plot_memory(plt, sessions: list[Session], input_name: str, path: str) -> bool:
    curves = {}
    for session in sessions:
        for run in session.runs:
            file = run_files(session, "memory", run["run_id"], ".csv")
            if run["mode"] == "memory" and run["input"] == input_name and file and run["lib"] not in curves:
                curves[run["lib"]] = read_numbers(file, ["op", "footprint", "live_bytes"])
    if not curves:
        return False
    libs = [lib for lib in all_libs(sessions) if lib in curves]
    colours = lib_colors(all_libs(sessions))
    figure, ax = plt.subplots(figsize=(8, 3.6))
    style_axes(ax)
    for lib in libs:
        ax.plot(curves[lib]["op"], [value / 2 ** 20 for value in curves[lib]["footprint"]],
                color=colours[lib], linewidth=2, label=lib)
    ax.set_xlabel("operations")
    ax.set_ylabel("physical footprint (MB)")
    ax.set_title(f"Memory: {input_name}", fontsize=10, loc="left")
    if len(libs) > 1:
        ax.legend(fontsize=8, frameon=False)
    finish_figure(plt, figure, path)
    return True


def plot_latency(plt, sessions: list[Session], input_name: str, path: str) -> bool:
    curves = {}  # lib -> kind -> percentile values
    unit = "cycles"
    for session in sessions:
        for run in session.runs:
            file = run_files(session, "latency", run["run_id"], ".pct.csv")
            if run["mode"] != "latency" or run["input"] != input_name or not file or run["lib"] in curves:
                continue
            per_kind = defaultdict(list)
            for row in read_dict_rows(file):
                per_kind[kind_name(row["kind"])].append([to_number(row[name]) for name in PERCENTILES])
            curves[run["lib"]] = {kind: [statistics.mean(column) for column in zip(*rows)]
                                  for kind, rows in per_kind.items()}
            meta = run_files(session, "latency", run["run_id"], ".meta.json")
            if meta:
                with open(meta) as handle:
                    unit = json.load(handle).get("unit", unit)
    if not curves:
        return False

    kinds = [kind for kind in KIND_NAMES if any(kind in per_kind for per_kind in curves.values())]
    kinds += sorted({kind for per_kind in curves.values() for kind in per_kind} - set(kinds))
    libs = [lib for lib in all_libs(sessions) if lib in curves]
    colours = lib_colors(all_libs(sessions))
    columns = min(3, len(kinds))
    rows = math.ceil(len(kinds) / columns)
    figure, axes = plt.subplots(rows, columns, squeeze=False, figsize=(4 * columns, 2.8 * rows), sharey=True)
    for ax in axes.flat:
        ax.set_visible(False)
    for ax, kind in zip(axes.flat, kinds):
        ax.set_visible(True)
        style_axes(ax)
        for lib in libs:
            if kind in curves[lib]:
                ax.plot(range(len(PERCENTILES)), curves[lib][kind], "-o", color=colours[lib], linewidth=2,
                        markersize=4, markeredgecolor="#ffffff", markeredgewidth=0.8, label=lib)
        ax.set_yscale("log")
        ax.set_xticks(range(len(PERCENTILES)))
        ax.set_xticklabels(PERCENTILES)
        ax.set_title(kind, fontsize=10, loc="left")
    axes[0, 0].set_ylabel(f"latency ({unit})")
    if len(libs) > 1:
        axes[0, 0].legend(fontsize=8, frameon=False)
    figure.suptitle(f"Latency: {input_name}", fontsize=10, x=0.01, ha="left", color=INK)
    finish_figure(plt, figure, path)
    return True


def plot_health(plt, sessions: list[Session], path: str) -> bool:
    disturbed = defaultdict(lambda: [0, 0])
    for session in sessions:
        e_cores = session.e_cores()
        for run in session.runs:
            for sample in session.samples.get(run["run_id"], []):
                disturbed[run["lib"]][0] += is_disturbed(sample, e_cores)
                disturbed[run["lib"]][1] += 1
    if not disturbed:
        return False

    calibration = defaultdict(list)
    for key, processes in collect(sessions).items():
        if key[1] == CALIBRATION:
            for process in processes:
                calibration[process.lib].append(process.median)

    libs = [lib for lib in all_libs(sessions) if lib in disturbed]
    colours = lib_colors(all_libs(sessions))
    figure, (left, right) = plt.subplots(1, 2, figsize=(9, 3.4))
    for ax in (left, right):
        style_axes(ax)
    left.bar(range(len(libs)), [disturbed[lib][0] / max(1, disturbed[lib][1]) * 100 for lib in libs],
             color=[colours[lib] for lib in libs], width=0.6)
    left.set_xticks(range(len(libs)))
    left.set_xticklabels(libs, rotation=30, ha="right", fontsize=8)
    left.set_ylabel("disturbed samples (%)")
    left.set_title("Disturbed samples", fontsize=10, loc="left")
    right.bar(range(len(libs)), [cv(calibration[lib]) * 100 for lib in libs],
              color=[colours[lib] for lib in libs], width=0.6)
    right.set_xticks(range(len(libs)))
    right.set_xticklabels(libs, rotation=30, ha="right", fontsize=8)
    right.set_ylabel("CV between processes (%)")
    right.set_title("Calibration loop", fontsize=10, loc="left")
    finish_figure(plt, figure, path)
    return True


# --------------------------
# Main
# --------------------------


def write_text(path: str, text: str) -> None:
    with open(path, "w") as file:
        file.write(text)
    print(f"Wrote: {path}")


def write_report(sessions: list[Session], out: str, aa: bool, summary: str | None, label: str | None) -> list[str]:
    """Write every output; return the paths written."""
    os.makedirs(out, exist_ok=True)
    written = []

    def save(name: str, text: str) -> None:
        path = os.path.join(out, name)
        write_text(path, text)
        written.append(path)

    verdicts = build_verdicts(sessions)
    save("verdicts.md", verdicts)
    save("health.md", build_health(sessions, aa))
    for input_name, text in build_causes(sessions).items():
        save(f"causes_{input_name}.md", text)

    plt = load_pyplot()
    if plt is None:
        print("matplotlib not found: plots skipped")
    else:
        inputs = sorted({run["input"] for session in sessions for run in session.runs})
        plots = [("scenarios.png", lambda path: plot_scenarios(plt, sessions, path)),
                 ("window.png", lambda path: plot_window(plt, sessions, path)),
                 ("health.png", lambda path: plot_health(plt, sessions, path))]
        for input_name in inputs:
            plots += [(f"speed_day_{input_name}.png", lambda path, name=input_name: plot_speed_day(plt, sessions, name, path)),
                      (f"latency_{input_name}.png", lambda path, name=input_name: plot_latency(plt, sessions, name, path)),
                      (f"memory_{input_name}.png", lambda path, name=input_name: plot_memory(plt, sessions, name, path))]
        for name, draw in plots:
            path = os.path.join(out, name)
            if draw(path):
                print(f"Wrote: {path}")
                written.append(path)

    if summary:
        os.makedirs(os.path.dirname(os.path.abspath(summary)), exist_ok=True)
        with open(summary, "w") as file:
            json.dump(build_summary(sessions, label), file, indent=2)
            file.write("\n")
        print(f"Wrote: {summary}")
        written.append(summary)

    print()
    print(verdicts)
    return written


def main(argv: list[str] | None = None) -> int:
    parser = ArgumentParser(description="Report on benchmark session folders")
    parser.add_argument("sessions", nargs="+", help="Session folders (bench-data/<date-time>)")
    parser.add_argument("--out", help="Output folder (default: report/ inside the first session)")
    parser.add_argument("--summary", help="Write the committed summary JSON to this path")
    parser.add_argument("--label", help="Label stored in the summary (required with --summary)")
    parser.add_argument("--aa", action="store_true", help="Add the A/A false-positive check to health.md")
    args = parser.parse_args(argv)

    if args.summary and not args.label:
        print("ERROR: --summary needs --label", file=sys.stderr)
        return 1
    for path in args.sessions:
        for name in ["session.json", "runs.csv", "samples.csv"]:
            if not os.path.exists(os.path.join(path, name)):
                print(f"ERROR: {os.path.join(path, name)} not found", file=sys.stderr)
                return 1

    sessions = [load_session(path, index) for index, path in enumerate(args.sessions)]
    out = args.out or os.path.join(args.sessions[0], "report")
    write_report(sessions, out, args.aa, args.summary, args.label)
    return 0


if __name__ == "__main__":
    sys.exit(main())
