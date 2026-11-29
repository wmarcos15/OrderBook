"""Make a calibration table from the flow.txt that research itch_flow writes.

Usage:
    make_tables.py [--group top20|all] [--day YYYY-MM-DD] FLOW_TXT > table.txt
    make_tables.py --compare A B

Table format (text, one record per line):
    # source flow.txt sha256=<hex> day=<YYYY-MM-DD> group=<group> tool=itch_flow
    key int int int ...
The first line is the header. Every other line is a key and its counts, separated by
single spaces. Counts only, never probabilities: the reader builds its own integer
alias tables. Keys come in this order, and the number of counts is fixed:

    trans.0 ... trans.7      8 counts each. Transition counts, row = previous event,
                             column = next event. Event = class * 2 + side, class
                             0 add, 1 cancel (D and X), 2 replace, 3 execution;
                             side 0 sell, 1 buy (so 0 = add sell, 1 = add buy, ...)
    mix.D, mix.X             1 count each. Cancels that remove the whole order (D)
                             and cancels that remove part of it (X)
    addDist                  92. Adds by distance from the best price on their side:
                             bucket 0 = improves the best, buckets 1 ... 65 = exactly
                             0 ... 64 ticks away, then one bucket per power of two
                             (64 to 127 ticks, 128 to 255, ...)
    lifeMsg.cancelled.0-24   48 each. Orders that were cancelled. Row = distance at add:
                             0 improves, 1 = 0 ticks, 2 = 1 tick, 3 = 2-3, 4 = 4-7, ...
                             22 = 2^20 ticks or more, 23 = no best on that side,
                             24 = added outside regular hours. Column b = lifetime in
                             messages of that stock: b = 0 for 0, else 2^(b-1) to
                             2^b - 1 messages (column 47 and above are capped)
    addSize.log2             40. Adds by size, same columns as above (size in shares)
    addSize.top              The 10 most common sizes as value:count pairs, most
                             common first
    uMove                    75. Replaces by price move in ticks, positive = toward the
                             best: -16 ... 16 are buckets 21 ... 53 (move + 37), beyond
                             that one bucket per power of two on each side
    uMat.same, uMat.changed  3 each. Replaces with the price the same / changed, split
                             by size down / same / up
    xShare                   11. Partial cancels by share of the remaining order that
                             was removed: tenths 0 ... 9, then 10 = all of it
    gDepthRatio              17. Aggressor group shares / shares at the best before it.
                             Upper edges: 0.01 0.02 0.05 0.1 0.2 0.3 0.5 0.7 0.9
                             0.999999 1.000001 1.5 2 3 5 10, last bucket above 10
    gLevels                  64. Aggressor groups by levels touched: 0 ... 62 exact, 63 = 63+
    gOrders                  33. Aggressor groups by orders touched: 0 ... 15 exact, then
                             16 = [16, 32), 17 = [32, 64) ... 32 = the last bucket
    winRange.1000 ...        33 each (also 10000, 100000, 1000000). Range in ticks of
                             the best price over windows of that many messages:
                             0 ... 15 exact, then one bucket per power of two
    spread                   92. Spread in ticks per message, same buckets as addDist
                             but 0 = crossed, 1 = locked, 2 = one tick, ...
    rm.D.pos                 4. Position of the order a D cancel removes: only order of
                             its level, head, middle, tail

winRange.*, spread and rm.D.pos are for validation only.

--compare prints the total variation distance (0 to 1) of the normalised counts, one
line per table: trans, mix, lifeMsg.cancelled and uMat as joint tables, the rest per key.
A key missing from either file is skipped.
"""

import hashlib
import os
import re
import sys
from argparse import ArgumentParser

TRANS_KEYS = [f"trans.{row}" for row in range(8)]
LIFE_KEYS = [f"lifeMsg.cancelled.{row}" for row in range(25)]
WINDOWS = [1000, 10000, 100000, 1000000]

# Keys written to the table, in order, with the number of counts each one has
KEYS = (
    [(key, 8) for key in TRANS_KEYS]
    + [("mix.D", 1), ("mix.X", 1), ("addDist", 92)]
    + [(key, 48) for key in LIFE_KEYS]
    + [("addSize.log2", 40), ("addSize.top", None), ("uMove", 75), ("uMat.same", 3), ("uMat.changed", 3)]
    + [("xShare", 11), ("gDepthRatio", 17), ("gLevels", 64), ("gOrders", 33)]
    + [(f"winRange.{window}", 33) for window in WINDOWS]
    + [("spread", 92), ("rm.D.pos", 4)]
)

# Keys that flow.txt does not have under their own name
DERIVED = {
    "mix.D": ("rm.D.empties", "rm.D.not"),
    "mix.X": ("rm.X.empties", "rm.X.not"),
}

HEADER = re.compile(r"^# source flow\.txt sha256=(\S+) day=(\S+) group=(\S+) tool=itch_flow$")

def sha256_of(path: str) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as file:
        for block in iter(lambda: file.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()

def parse_flow(lines: list[str], group: str) -> dict[str, list[str]]:
    """Return the tokens of every 'group.key' line, keyed by key."""
    prefix = group + "."
    values: dict[str, list[str]] = {}
    for line in lines:
        tokens = line.split()
        if not tokens or not tokens[0].startswith(prefix):
            continue
        values[tokens[0][len(prefix):]] = tokens[1:]
    return values

def to_ints(key: str, tokens: list[str]) -> list[int]:
    try:
        return [int(token) for token in tokens]
    except ValueError:
        raise ValueError(f"key {key} has a value that is not an integer")

def build_table(values: dict[str, list[str]]) -> list[tuple[str, list[str]]]:
    """Return the (key, tokens) records of the table, or raise ValueError for a missing key."""
    records = []
    for key, expected in KEYS:
        if key in DERIVED:
            counts = []
            for source in DERIVED[key]:
                if source not in values:
                    raise ValueError(f"flow.txt has no {source}, needed for {key}")
                counts.append(to_ints(source, values[source])[0])
            records.append((key, [str(sum(counts))]))
            continue

        if key not in values:
            raise ValueError(f"flow.txt has no {key}")
        tokens = values[key]
        if expected is not None and len(tokens) != expected:
            raise ValueError(f"{key} has {len(tokens)} counts, expected {expected}")
        if key != "addSize.top":
            to_ints(key, tokens)
        records.append((key, tokens))
    return records

def day_from_path(path: str) -> str:
    match = re.search(r"itch-(\d{4}-\d{2}-\d{2})", os.path.abspath(path))
    return match.group(1) if match else "unknown"

def write_table(flow_path: str, group: str, day: str, out) -> None:
    with open(flow_path) as file:
        lines = file.read().splitlines()
    records = build_table(parse_flow(lines, group))

    print(f"# source flow.txt sha256={sha256_of(flow_path)} day={day} group={group} tool=itch_flow", file=out)
    for key, tokens in records:
        print(" ".join([key] + tokens), file=out)

# --------------------------
# Compare
# --------------------------

def read_table(path: str) -> dict[str, list[str]]:
    with open(path) as file:
        lines = file.read().splitlines()
    if not lines or not HEADER.match(lines[0]):
        raise ValueError(f"{path} has no table header")

    table = {}
    for line in lines[1:]:
        tokens = line.split()
        if tokens:
            table[tokens[0]] = tokens[1:]
    return table

def family_of(key: str) -> str:
    if key.startswith("trans."): return "trans"
    if key.startswith("lifeMsg.cancelled."): return "lifeMsg.cancelled"
    if key.startswith("mix."): return "mix"
    if key.startswith("uMat."): return "uMat"
    return key

def counts_of(key: str, tokens: list[str]) -> dict[tuple[str, str], int]:
    """Return the counts as {(key, position): count} so that tables can be joined."""
    if key == "addSize.top":
        pairs = [token.split(":") for token in tokens]
        return {(key, value): int(count) for value, count in pairs}
    return {(key, str(position)): int(token) for position, token in enumerate(tokens)}

def total_variation(first: dict, second: dict) -> float:
    total_first = sum(first.values())
    total_second = sum(second.values())
    if total_first == 0 or total_second == 0:
        return 0.0 if total_first == total_second else 1.0

    distance = 0.0
    for position in set(first) | set(second):
        distance += abs(first.get(position, 0) / total_first - second.get(position, 0) / total_second)
    return distance / 2

def compare_tables(first: dict[str, list[str]], second: dict[str, list[str]]) -> list[tuple[str, float]]:
    families: dict[str, list[dict]] = {}
    for key, _ in KEYS:
        if key not in first or key not in second:
            continue
        families.setdefault(family_of(key), []).append(key)

    result = []
    for family, keys in families.items():
        joined_first: dict = {}
        joined_second: dict = {}
        for key in keys:
            joined_first.update(counts_of(key, first[key]))
            joined_second.update(counts_of(key, second[key]))
        result.append((family, total_variation(joined_first, joined_second)))
    return result

def main() -> int:
    parser = ArgumentParser(description="Make a calibration table from flow.txt, or compare two tables")
    parser.add_argument("flow", nargs="?", help="flow.txt written by itch_flow")
    parser.add_argument("--group", default="top20", help="Line group of flow.txt to use (top20 or all)")
    parser.add_argument("--day", help="Day for the header (default: taken from the path)")
    parser.add_argument("--compare", nargs=2, metavar=("A", "B"), help="Print the total variation distance per table")
    args = parser.parse_args()

    try:
        if args.compare:
            first = read_table(args.compare[0])
            second = read_table(args.compare[1])
            for name, distance in compare_tables(first, second):
                print(f"{name} {distance:.4f}")
            return 0

        if args.flow is None:
            print("ERROR: flow.txt is required", file=sys.stderr)
            return 2
        write_table(args.flow, args.group, args.day or day_from_path(args.flow), sys.stdout)
    except (OSError, ValueError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 1
    return 0

if __name__ == "__main__":
    sys.exit(main())
