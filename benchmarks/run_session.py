#!/usr/bin/env python3
"""Run a benchmark session: every process of a plan, one at a time, into a session folder.

    run_session.py PLAN [--out bench-data] [--dry-run] [--force] [--build] [--note TEXT]
                   [--driver PATH] [--lib-dir DIR] [--inputs-dir DIR]

The terminal stays silent while measuring (an active terminal raises the noise on every P-core):
progress goes to progress.log in the session folder and one line is printed at the end.

An input's samples sets the samples of each speed run (the driver's --samples, 5 by default).
Scenario runs ignore ops_per_sample, so samples is what sets their length.
"""
import csv
import hashlib
import json
import os
import platform
import random
import re
import shutil
import struct
import subprocess
import sys
import time
from argparse import SUPPRESS, ArgumentParser
from collections import Counter
from dataclasses import dataclass
from datetime import datetime, timezone

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

PASSES = ["check", "speed", "latency", "memory", "labels"]
PASSES_WITH_FILE = ["check", "latency", "labels"]  # these cannot read a pipe
MAX_WINDOW = 262144
SKIPPED = 10
DEFAULT_FOOTPRINT_MB = 2048
DEFAULT_ROUNDS = 12

RUN_COLUMNS = ["run_id", "round", "slot", "lib", "lib_file", "input", "variant", "mode", "window", "pid",
               "start_utc", "seconds", "exit_code", "status", "reason", "ops", "checksum", "checksum_ok",
               "mismatches", "peak_footprint_mb", "new_calls", "new_bytes", "user_s", "system_s", "cycles",
               "pcycles", "instructions"]

# What the driver's final JSON line calls each column
RESULT_FIELDS = ["status", "reason", "ops", "checksum", "checksum_ok", "mismatches", "peak_footprint_mb",
                 "new_calls", "new_bytes", "user_s", "system_s", "cycles", "pcycles", "instructions"]

# The environment every process gets
FIXED_ENV = {"PATH": "/usr/bin:/bin:/usr/sbin:/sbin", "LANG": "C", "LC_ALL": "C"}

# The replay header, as in harness/replay_format.hpp
HEADER_FORMAT = "<8s5I3i5Q32s64s32s"
HEADER_FIELDS = ["version", "header_size", "record_size", "kind", "books", "tick", "min_price", "max_price",
                 "snapshot_records", "timed_records", "checkpoint_count", "seed", "source_size"]


class PlanError(Exception):
    pass


# --------------------------
# Plan
# --------------------------

def default_vars() -> dict[str, str]:
    return {
        "ROOT": ROOT,
        "BUILD": os.path.join(ROOT, "build"),
        "GEN": "${BUILD}/benchmarks/gen/orderbook_gen",
        "PATCHES": os.path.expanduser("~/Developer/orderbook-research/patches"),
    }


def expand(text: str, values: dict[str, str]) -> str:
    """Replace ${NAME} with its value, repeatedly so a value may use another one."""
    for _ in range(4):
        text = re.sub(r"\$\{(\w+)\}", lambda match: values.get(match.group(1), match.group(0)), text)
    return text


def plan_vars(plan: dict) -> dict[str, str]:
    """Defaults, then the plan's own values, then the environment (for the names the plan knows)."""
    values = default_vars()
    values.update(plan.get("vars", {}))
    for name in list(values):
        if name in os.environ:
            values[name] = os.environ[name]
    return {name: os.path.expanduser(value) for name, value in values.items()}


def normalise_lib(entry) -> dict:
    """A library is a name, or {name, lib, window, spec}; lib is the file's name part."""
    if isinstance(entry, str):
        entry = {"name": entry}
    if not isinstance(entry, dict) or "name" not in entry:
        raise PlanError(f"a library needs a name: {entry!r}")

    lib = {"name": entry["name"], "lib": entry.get("lib", entry["name"]), "window": entry.get("window", 0)}
    if "spec" in entry:
        lib["spec"] = entry["spec"]
    if not isinstance(lib["window"], int) or not 0 <= lib["window"] <= MAX_WINDOW:
        raise PlanError(f"library {lib['name']}: window must be a number from 0 to {MAX_WINDOW}")
    return lib


def normalise_input(entry: dict, default_rounds: int) -> dict:
    if not isinstance(entry, dict) or "name" not in entry:
        raise PlanError(f"an input needs a name: {entry!r}")

    name = entry["name"]
    kinds = [key for key in ("file", "scenario", "pipe") if key in entry]
    if len(kinds) != 1:
        raise PlanError(f"input {name}: use exactly one of file, scenario (with background) and pipe")
    if "scenario" in entry and "background" not in entry:
        raise PlanError(f"input {name}: a scenario needs a background file")
    if "pipe" in entry and (not isinstance(entry["pipe"], list) or not entry["pipe"]):
        raise PlanError(f"input {name}: pipe must be a command as a list")

    passes = entry.get("passes", ["check", "speed"] if "pipe" not in entry else ["speed"])
    for item in passes:
        if item not in PASSES:
            raise PlanError(f"input {name}: unknown pass {item}")
    if "pipe" in entry:
        for item in passes:
            if item in PASSES_WITH_FILE:
                raise PlanError(f"input {name}: a pipe cannot take the {item} pass")
    if "scenario" in entry and any(item in ("latency", "labels") for item in passes):
        raise PlanError(f"input {name}: a scenario has no latency or labels pass")

    normal = dict(entry)
    normal["passes"] = passes
    normal["rounds"] = entry.get("rounds", default_rounds)
    normal["processes"] = entry.get("processes", 1)
    for key in ("rounds", "processes"):
        if not isinstance(normal[key], int) or normal[key] < 1:
            raise PlanError(f"input {name}: {key} must be a positive number")
    if "samples" in entry and (type(entry["samples"]) is not int or entry["samples"] < 1):
        raise PlanError(f"input {name}: samples must be a positive number")
    return normal


def validate_plan(plan: dict) -> dict:
    """Return the plan with its defaults filled in, or raise PlanError."""
    for key in ("name", "libs", "inputs"):
        if key not in plan:
            raise PlanError(f"the plan needs {key}")

    normal = dict(plan)
    normal["libs"] = [normalise_lib(entry) for entry in plan["libs"]]
    names = [lib["name"] for lib in normal["libs"]]
    if not names:
        raise PlanError("the plan needs at least one library")
    if len(set(names)) != len(names):
        raise PlanError("library names must be different")

    normal["rounds"] = plan.get("rounds", DEFAULT_ROUNDS)
    if not isinstance(normal["rounds"], int) or normal["rounds"] < 1:
        raise PlanError("rounds must be a positive number")

    normal["inputs"] = [normalise_input(entry, normal["rounds"]) for entry in plan["inputs"]]
    input_names = [entry["name"] for entry in normal["inputs"]]
    if not input_names:
        raise PlanError("the plan needs at least one input")
    if len(set(input_names)) != len(input_names):
        raise PlanError("input names must be different")

    normal["seed"] = plan.get("seed", 1)
    normal["max_footprint_mb"] = plan.get("max_footprint_mb", DEFAULT_FOOTPRINT_MB)
    if not isinstance(normal["max_footprint_mb"], int) or normal["max_footprint_mb"] < 1:
        raise PlanError("max_footprint_mb must be a positive number")

    # A name, or a library with its own window, like the entries of libs
    labels_lib = plan.get("labels_lib")
    normal["labels_lib"] = normalise_lib(labels_lib) if labels_lib is not None else None
    if normal["labels_lib"] is None and any("labels" in entry["passes"] for entry in normal["inputs"]):
        raise PlanError("an input has the labels pass but the plan has no labels_lib")

    normal["compare"] = [list(pair) for pair in plan.get("compare", default_compare(names))]
    for pair in normal["compare"]:
        if len(pair) != 2 or any(name not in names for name in pair):
            raise PlanError(f"compare must be pairs of library names: {pair!r}")
    return normal


def default_compare(names: list[str]) -> list[list[str]]:
    """Each library against the previous one, main against the latest release, patches against main."""
    pairs = [[names[i - 1], names[i]] for i in range(1, len(names))]
    releases = [name for name in names if re.fullmatch(r"v\d+(\.\d+)*", name)]
    if "main" in names and releases and [releases[-1], "main"] not in pairs:
        pairs.append([releases[-1], "main"])
    for name in names:
        if name.startswith("patch") and "main" in names and ["main", name] not in pairs:
            pairs.append(["main", name])
    return pairs


def load_plan(path: str) -> dict:
    with open(path) as file:
        plan = json.load(file)
    return validate_plan(plan)


# --------------------------
# Run order
# --------------------------

def block_order(names: list[str], rng: random.Random) -> list[str]:
    """A seeded permutation followed by its reverse (ABBA for two): a linear drift cancels."""
    order = list(names)
    rng.shuffle(order)
    return order + order[::-1]


@dataclass
class Run:
    index: int
    round: int
    slot: int
    lib: str
    input: str
    mode: str

    def run_id(self, lib_number: int) -> str:
        return f"{self.index:04d}-L{lib_number:02d}-{self.input}-{self.mode}"


def build_run_list(plan: dict) -> list[Run]:
    """Check passes first, then the speed rounds, then latency, memory and labels."""
    rng = random.Random(plan["seed"])
    names = [lib["name"] for lib in plan["libs"]]
    inputs = plan["inputs"]
    runs: list[Run] = []

    counts = Counter()

    def add(round_number: int, slot: int | None, lib: str, input_name: str, mode: str) -> None:
        # Outside the speed rounds the slot counts the runs of the same pass
        if slot is None:
            slot = counts[mode]
            counts[mode] += 1
        runs.append(Run(len(runs) + 1, round_number, slot, lib, input_name, mode))

    # Check
    for entry in inputs:
        if "check" in entry["passes"]:
            for lib in names:
                add(0, None, lib, entry["name"], "check")

    # Speed rounds: file and scenario inputs mirrored, a pipe input once per round
    speed_inputs = [entry for entry in inputs if "speed" in entry["passes"]]
    total_rounds = max([entry["rounds"] if "pipe" not in entry else entry["processes"] for entry in speed_inputs],
                       default=0)
    for round_number in range(1, total_rounds + 1):
        slot = 0
        for entry in speed_inputs:
            if "pipe" in entry:
                if round_number > entry["processes"]:
                    continue
                order = block_order(names, rng)[:len(names)]
                if round_number % 2 == 0:
                    order = order[::-1]
            else:
                if round_number > entry["rounds"]:
                    continue
                order = block_order(names, rng)
            for lib in order:
                add(round_number, slot, lib, entry["name"], "speed")
                slot += 1

    # Latency and memory, one process per library and input
    for mode in ("latency", "memory"):
        for entry in inputs:
            if mode in entry["passes"]:
                order = list(names)
                rng.shuffle(order)
                for lib in order:
                    add(0, None, lib, entry["name"], mode)

    # Labels, from the labels library only
    for entry in inputs:
        if "labels" in entry["passes"]:
            add(0, None, plan["labels_lib"]["name"], entry["name"], "labels")
    return runs


# --------------------------
# Driver command and result
# --------------------------

def input_argument(entry: dict) -> str:
    if "pipe" in entry:
        return "-"
    return entry["background"] if "scenario" in entry else entry["file"]


def driver_command(plan: dict, driver: str, lib_path: str, lib: dict, run: Run, entry: dict, out_dir: str,
                   run_id: str) -> list[str]:
    command = [driver, "--lib", lib_path, "--mode", run.mode, "--input", input_argument(entry),
               "--out", out_dir, "--run-id", run_id, "--seed", str(plan["seed"]),
               "--max-footprint-mb", str(entry.get("max_footprint_mb", plan["max_footprint_mb"]))]
    if "scenario" in entry:
        command += ["--scenario", entry["scenario"]]
    if lib["window"]:
        command += ["--window", str(lib["window"])]
    if "ops_per_sample" in entry:
        command += ["--ops-per-sample", str(entry["ops_per_sample"])]
    # Only the speed runs take samples: the other modes keep the driver's own lengths
    if run.mode == "speed" and "samples" in entry:
        command += ["--samples", str(entry["samples"])]
    return command


def parse_result(text: str, exit_code: int) -> dict:
    """The driver's final JSON line as runs.csv fields; a process without one is a crash."""
    fields = {name: "" for name in RESULT_FIELDS}
    result = None
    for line in reversed(text.strip().splitlines()):
        try:
            result = json.loads(line)
            break
        except json.JSONDecodeError:
            continue

    if not isinstance(result, dict):
        fields["status"] = "crashed"
        fields["reason"] = "no result line"
        return fields

    for name in RESULT_FIELDS:
        if name in result:
            fields[name] = result[name]
    if isinstance(fields["checksum_ok"], bool):
        fields["checksum_ok"] = int(fields["checksum_ok"])
    if exit_code == SKIPPED and not fields["status"]:
        fields["status"] = "skipped"
    return fields


# --------------------------
# Machine and checklist
# --------------------------

def capture(command: list[str]) -> str:
    """The output of a command, or an empty text when it cannot run."""
    try:
        done = subprocess.run(command, capture_output=True, text=True, timeout=30, env=FIXED_ENV)
        return done.stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return ""


def sysctl(name: str) -> str:
    return capture(["sysctl", "-n", name])


def machine_info() -> dict:
    info = {"system": platform.system(), "release": platform.release(), "machine": platform.machine()}
    if platform.system() != "Darwin":
        info["cpus"] = os.cpu_count()
        info["e_cores"] = []
        return info

    info["hw_model"] = sysctl("hw.model")
    info["cpu"] = sysctl("machdep.cpu.brand_string")
    info["memsize"] = sysctl("hw.memsize")
    performance = int(sysctl("hw.perflevel0.logicalcpu") or 0)
    efficiency = int(sysctl("hw.perflevel1.logicalcpu") or 0)
    info["p_cores_count"] = performance
    info["e_cores_count"] = efficiency
    # The efficiency cores take the lowest CPU numbers
    info["e_cores"] = list(range(efficiency))
    info["p_cores"] = list(range(efficiency, efficiency + performance))
    info["sw_vers"] = capture(["sw_vers"])
    info["compiler"] = capture([os.environ.get("CXX", "c++"), "--version"]).splitlines()[:1]
    return info


def on_battery() -> bool:
    return "Battery Power" in capture(["pmset", "-g", "batt"])


def low_power_mode() -> bool:
    for line in capture(["pmset", "-g"]).splitlines():
        if "lowpowermode" in line.lower():
            return line.split()[-1] == "1"
    return False


def battery_percent() -> str:
    match = re.search(r"(\d+)%", capture(["pmset", "-g", "batt"]))
    return match.group(1) if match else ""


def top_idle() -> str:
    match = re.search(r"([\d.]+)% idle", capture(["top", "-l", "2", "-n", "0", "-s", "1"]))
    return match.group(1) if match else ""


def checklist(note: str) -> dict:
    """The state of the machine at one moment, as text where it is not a plain number."""
    items = {
        "utc": utc_now(),
        "on_battery": on_battery() if platform.system() == "Darwin" else False,
        "lowpowermode": low_power_mode() if platform.system() == "Darwin" else False,
        "battery_percent": battery_percent() if platform.system() == "Darwin" else "",
        "therm": capture(["pmset", "-g", "therm"]),
        "load_average": list(os.getloadavg()),
        "top_idle_percent": top_idle(),
        "spotlight": capture(["mdutil", "-s", "/"]),
        "time_machine": capture(["tmutil", "status"]),
        "session_idle": note,
    }
    return items


def utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


# --------------------------
# Files
# --------------------------

def sha256_of(path: str) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as file:
        for block in iter(lambda: file.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def read_header(path: str) -> dict:
    """The fields of a replay header, or an empty dict for a file that is not one."""
    try:
        with open(path, "rb") as file:
            raw = file.read(struct.calcsize(HEADER_FORMAT))
        values = struct.unpack(HEADER_FORMAT, raw)
    except (OSError, struct.error):
        return {}

    if values[0] != b"OBREPLAY":
        return {}
    header = dict(zip(HEADER_FIELDS, values[1:14]))
    header["stream_name"] = values[16].split(b"\0")[0].decode("ascii", "replace")
    return header


def library_path(lib_dir: str, lib: str) -> str:
    extension = "dylib" if platform.system() == "Darwin" else "so"
    return os.path.join(lib_dir, f"libbench-{lib}.{extension}")


def input_path(inputs_dir: str, entry: dict) -> str | None:
    name = entry.get("background", entry.get("file"))
    return os.path.join(inputs_dir, name) if name else None


# --------------------------
# Session
# --------------------------

class Session:
    def __init__(self, plan: dict, options, folder: str):
        self.plan = plan
        self.options = options
        self.folder = folder
        self.log_path = os.path.join(folder, "progress.log")
        self.stderr_path = os.path.join(folder, "driver-stderr.log")
        self.libs_dir = os.path.join(folder, "libs")
        self.copies: dict[str, str] = {}
        self.entries = {entry["name"]: entry for entry in plan["inputs"]}
        self.libs = {lib["name"]: lib for lib in plan["libs"]}
        if plan["labels_lib"]:
            self.libs[plan["labels_lib"]["name"]] = plan["labels_lib"]
        self.excluded: set[tuple[str, str]] = set()

    def log(self, text: str) -> None:
        with open(self.log_path, "a") as file:
            file.write(f"{utc_now()} {text}\n")

    def copy_libraries(self) -> None:
        """Equal-length paths: L00.dylib, L01.dylib, ..."""
        os.makedirs(self.libs_dir)
        extension = os.path.splitext(library_path("", "x"))[1]
        for number, name in enumerate(self.libs):
            target = os.path.join(self.libs_dir, f"L{number:02d}{extension}")
            shutil.copyfile(library_path(self.options.lib_dir, self.libs[name]["lib"]), target)
            os.chmod(target, 0o755)
            self.copies[name] = target

    def library_info(self, name: str) -> dict:
        text = capture([self.options.driver, "--lib", self.copies[name], "--info"])
        try:
            info = json.loads(text.splitlines()[-1])
        except (json.JSONDecodeError, IndexError):
            info = {}
        lib = self.libs[name]
        return {"name": name, "file": os.path.basename(self.copies[name]), "sha256": sha256_of(self.copies[name]),
                "window": lib["window"], "rev": lib.get("spec", ""), "commit": info.get("commit", ""),
                "flags": info.get("flags", ""), "api": info.get("api", ""), "caps": info.get("caps", 0),
                "info": info}

    def input_info(self, entry: dict) -> dict:
        info = {"name": entry["name"]}
        path = input_path(self.options.inputs_dir, entry)
        if path:
            info.update({"path": path, "sha256": sha256_of(path), "header": read_header(path)})
        else:
            info["pipe"] = entry["pipe"]
        if "scenario" in entry:
            info["scenario"] = entry["scenario"]
        return info

    def write_meta(self, runs: list[Run], extra: dict) -> None:
        meta = {"plan": self.plan, "seed": self.plan["seed"],
                "run_order": [run.run_id(self.lib_number(run.lib)) for run in runs]}
        meta.update(extra)
        with open(os.path.join(self.folder, "session.json"), "w") as file:
            json.dump(meta, file, indent=2, sort_keys=True)
            file.write("\n")

    def lib_number(self, name: str) -> int:
        return list(self.libs).index(name)

    def execute(self, run: Run, writer, handle) -> dict:
        entry = self.entries[run.input]
        lib = self.libs[run.lib]
        run_id = run.run_id(self.lib_number(run.lib))
        command = driver_command(self.plan, self.options.driver, self.copies[run.lib], lib, run, entry,
                                 self.folder, run_id)

        start_utc = utc_now()
        start = time.monotonic()
        exit_code, output, pid = self.launch(command, entry, run_id)
        seconds = time.monotonic() - start

        fields = parse_result(output, exit_code)
        row = {"run_id": run_id, "round": run.round, "slot": run.slot, "lib": run.lib,
               "lib_file": os.path.basename(self.copies[run.lib]), "input": run.input,
               "variant": entry.get("scenario", "replay"), "mode": run.mode, "window": lib["window"],
               "pid": pid, "start_utc": start_utc, "seconds": f"{seconds:.3f}", "exit_code": exit_code}
        row.update(fields)
        writer.writerow(row)
        handle.flush()
        return row

    def launch(self, command: list[str], entry: dict, run_id: str) -> tuple[int, str, int]:
        with open(self.stderr_path, "a") as errors:
            errors.write(f"== {run_id}\n")
            errors.flush()
            generator = None
            stdin = None
            if "pipe" in entry:
                argv = [expand(part, plan_vars(self.plan)) for part in entry["pipe"]]
                generator = subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=errors, env=FIXED_ENV)
                stdin = generator.stdout

            process = subprocess.Popen(command, stdin=stdin, stdout=subprocess.PIPE, stderr=errors, text=True,
                                       env=FIXED_ENV, cwd=self.options.inputs_dir)
            if generator:
                generator.stdout.close()
            try:
                output, _ = process.communicate()
            except BaseException:
                process.kill()
                if generator:
                    generator.kill()
                raise
            if generator:
                generator.wait()
            return process.returncode, output, process.pid


def run_all(session: Session, runs: list[Run], writer, handle) -> dict:
    """Execute the runs in order; return the counts."""
    counts = {"ran": 0, "failed": 0, "skipped": 0, "left_out": 0}
    for run in runs:
        key = (run.lib, run.input)
        if key in session.excluded:
            counts["left_out"] += 1
            session.log(f"left out {run.index:04d} {run.mode} {run.lib} {run.input}")
            continue

        row = session.execute(run, writer, handle)
        counts["ran"] += 1
        if row["exit_code"] == SKIPPED:
            counts["skipped"] += 1
            session.excluded.add(key)
        elif row["exit_code"] != 0:
            counts["failed"] += 1
            session.excluded.add(key)
        session.log(f"done {row['run_id']} exit {row['exit_code']} {row['seconds']} s {row['reason']}")
    return counts


# --------------------------
# Main
# --------------------------

def print_run_list(plan: dict, runs: list[Run], options) -> None:
    numbers = {name: number for number, name in enumerate(session_names(plan))}
    print(f"plan {plan['name']}: {len(runs)} runs, seed {plan['seed']}, one process at a time")
    for run in runs:
        entry = next(entry for entry in plan["inputs"] if entry["name"] == run.input)
        what = entry.get("scenario", "replay")
        print(f"{run.run_id(numbers[run.lib])}  round {run.round:2d}  slot {run.slot:3d}  {run.mode:8s} "
              f"{run.lib} on {run.input} ({what})")
    for lib in session_libs(plan):
        if not os.path.exists(library_path(options.lib_dir, lib["lib"])):
            print(f"note: {library_path(options.lib_dir, lib['lib'])} does not exist yet "
                  f"(build_libs.sh builds it)")


def session_names(plan: dict) -> list[str]:
    return [lib["name"] for lib in session_libs(plan)]


def session_libs(plan: dict) -> list[dict]:
    libs = list(plan["libs"])
    if plan["labels_lib"]:
        libs.append(plan["labels_lib"])
    return libs


def preflight(options) -> list[str]:
    """What stops a session: the reasons, empty when it may start."""
    problems = []
    if platform.system() == "Darwin" and not options.force:
        if on_battery():
            problems.append("the machine is on battery power (--force overrides)")
        if low_power_mode():
            problems.append("Low Power Mode is on (--force overrides)")
    if not os.path.exists(options.driver):
        problems.append(f"the driver is missing: {options.driver}")
    return problems


def build_libraries(plan: dict, options) -> int:
    specs = [expand(spec, plan_vars(plan)) for spec in plan.get("specs", [])]
    if not specs:
        return 0
    command = [os.path.join(HERE, "build_libs.sh"), "--out", options.lib_dir] + specs
    return subprocess.run(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode


def resolve_options(arguments, plan: dict):
    values = plan_vars(plan)
    arguments.driver = os.path.abspath(arguments.driver or expand(plan.get("driver", "${BUILD}/benchmarks/driver/orderbook_bench"), values))
    arguments.lib_dir = os.path.abspath(arguments.lib_dir or expand(plan.get("lib_dir", "${ROOT}/build-bench/libs"), values))
    arguments.inputs_dir = os.path.abspath(arguments.inputs_dir or expand(plan.get("inputs_dir", "${ROOT}/bench-inputs"), values))
    arguments.out = os.path.abspath(arguments.out)
    return arguments


def keep_awake(arguments: list[str]) -> None:
    """Run again under caffeinate, which keeps the machine awake for the whole session."""
    if platform.system() != "Darwin" or shutil.which("caffeinate") is None:
        return
    os.execvp("caffeinate", ["caffeinate", "-dimsu", sys.executable, "-I", os.path.abspath(__file__)]
              + arguments + ["--caffeinated"])


def parse_arguments(argv: list[str]):
    parser = ArgumentParser(description="Run a benchmark session from a plan.")
    parser.add_argument("plan", help="the plan JSON file")
    parser.add_argument("--out", default=os.path.join(ROOT, "bench-data"), help="folder for session folders")
    parser.add_argument("--dry-run", action="store_true", help="print the run list and run nothing")
    parser.add_argument("--force", action="store_true", help="run on battery or in Low Power Mode")
    parser.add_argument("--build", action="store_true", help="build the plan's libraries first (specs in the plan)")
    parser.add_argument("--note", default="not confirmed", help="the note on how idle the session was")
    parser.add_argument("--driver", help="the orderbook_bench executable")
    parser.add_argument("--lib-dir", help="the folder with the libbench-NAME libraries")
    parser.add_argument("--inputs-dir", help="the folder with the replay inputs")
    parser.add_argument("--caffeinated", action="store_true", help=SUPPRESS)
    return parser.parse_args(argv)


def main(argv: list[str]) -> int:
    arguments = parse_arguments(argv)
    try:
        plan = load_plan(arguments.plan)
    except (OSError, json.JSONDecodeError, PlanError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 1

    options = resolve_options(arguments, plan)
    runs = build_run_list(plan)
    if options.dry_run:
        print_run_list(plan, runs, options)
        return 0

    problems = preflight(options)
    if problems:
        for problem in problems:
            print(f"ERROR: {problem}", file=sys.stderr)
        return 1

    if not options.caffeinated:
        keep_awake(argv)

    if options.build and build_libraries(plan, options) != 0:
        print("ERROR: build_libs.sh failed", file=sys.stderr)
        return 1

    missing = [library_path(options.lib_dir, lib["lib"]) for lib in session_libs(plan)
               if not os.path.exists(library_path(options.lib_dir, lib["lib"]))]
    missing += [path for path in (input_path(options.inputs_dir, entry) for entry in plan["inputs"])
                if path and not os.path.exists(path)]
    if missing:
        for path in missing:
            print(f"ERROR: missing {path}", file=sys.stderr)
        return 1

    folder = os.path.join(options.out, datetime.now().strftime("%Y-%m-%d-%H%M%S"))
    os.makedirs(folder)
    session = Session(plan, options, folder)
    session.copy_libraries()

    machine = machine_info()
    meta = {"machine": machine, "libs": [session.library_info(name) for name in session.libs],
            "inputs": [session.input_info(entry) for entry in plan["inputs"]],
            "checklist": {"start": checklist(options.note)}, "status": "running"}
    session.write_meta(runs, meta)
    session.log(f"start plan {plan['name']}, {len(runs)} runs")

    started = time.monotonic()
    counts = {"ran": 0, "failed": 0, "skipped": 0, "left_out": 0}
    status = "finished"
    with open(os.path.join(folder, "runs.csv"), "w", newline="") as handle:
        writer = csv.DictWriter(handle, fieldnames=RUN_COLUMNS)
        writer.writeheader()
        handle.flush()
        try:
            counts = run_all(session, runs, writer, handle)
        except KeyboardInterrupt:
            status = "interrupted"

    meta["checklist"]["end"] = checklist(options.note)
    meta["status"] = status
    meta["counts"] = counts
    session.write_meta(runs, meta)
    session.log(f"{status}: {counts}")

    minutes = (time.monotonic() - started) / 60
    print(f"{status}: {folder}: {counts['ran']} runs, {counts['failed']} failed, {counts['skipped']} skipped, "
          f"{counts['left_out']} left out, {minutes:.1f} min")
    return 0 if status == "finished" else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
