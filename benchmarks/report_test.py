import csv
import contextlib
import importlib.util
import io
import json
import math
import os
import random
import tempfile
import unittest

import report

HAS_MATPLOTLIB = importlib.util.find_spec("matplotlib") is not None
ROUNDS = 12


def write_csv(path: str, header: list[str], rows: list[list]) -> None:
    with open(path, "w", newline="") as file:
        writer = csv.writer(file)
        writer.writerow(header)
        writer.writerows(rows)


def make_session(root: str, slower_by: float = 1.05, seed: int = 7) -> str:
    """A synthetic session folder laid out as the driver and runner write it."""
    rng = random.Random(seed)
    path = os.path.join(root, "2026-11-28-120000")
    for folder in ["latency", "memory", "labels", "blocks"]:
        os.makedirs(os.path.join(path, folder))

    libs = ["v2.3.0", "main"]
    meta = {
        "plan": {"name": "synthetic", "compare": [["v2.3.0", "main"]]},
        "seed": 1,
        "machine": {"hw.model": "Mac", "p_cores": [4, 5, 6, 7], "e_cores": [0, 1, 2, 3]},
        "checklist": {"ac": True, "lowpowermode": False},
        "libs": [{"name": lib, "sha256": "00"} for lib in libs],
    }
    with open(os.path.join(path, "session.json"), "w") as file:
        json.dump(meta, file)

    run_header = ["run_id", "round", "slot", "lib", "lib_file", "input", "variant", "mode", "window", "pid",
                  "start_utc", "seconds", "exit_code", "status", "reason", "ops", "checksum", "checksum_ok",
                  "mismatches", "peak_footprint_mb", "new_calls", "new_bytes", "user_s", "system_s", "cycles",
                  "pcycles", "instructions"]
    sample_header = ["run_id", "lib", "input", "variant", "phase", "sample", "first_op", "ops", "ticks", "ns",
                     "ns_per_op", "cycles", "pcycles", "instructions", "cpu_ns", "cpu0", "cpu1", "new_calls",
                     "new_bytes"]
    runs, samples = [], []

    def add_run(run_id, round_number, slot, lib, input_name, variant, mode, exit_code=0, reason=""):
        runs.append([run_id, round_number, slot, lib, "L00.dylib", input_name, variant, mode, 0, 1000 + len(runs),
                     f"2026-11-28T12:{len(runs) // 60:02d}:{len(runs) % 60:02d}Z", 1.0, exit_code,
                     "ok" if exit_code == 0 else "skipped", reason, 1000, 1, 1, 0, 100, 0, 0, 1.0, 0.1, 0, 0, 0])

    def add_sample(run_id, lib, input_name, variant, phase, sample, ns_per_op, disturbed=False):
        ops = 1000
        ns = ns_per_op * ops
        cpu0 = 1 if disturbed else 5
        samples.append([run_id, lib, input_name, variant, phase, sample, sample * ops, ops, 0, ns, ns_per_op, 100,
                        100, 3 * ops, ns, cpu0, 5, 0, 0])

    # Variants: add_join is slower on main, the rest is the same code
    shape = [("scn", "add_join@typical", 1, 20.0, slower_by), ("scn", "add_join@typical", 2, 18.0, 1.0),
             ("scn", "cancel_tail@typical", 1, 15.0, 1.0), ("bg-typical", "replay", 0, 30.0, 1.0),
             ("scn", report.CALIBRATION, 3, 0.9, 1.0)]
    for round_number in range(ROUNDS):
        order = libs + libs[::-1] if round_number % 2 == 0 else libs[::-1] + libs
        for slot, lib in enumerate(order):
            run_id = f"r{round_number:02d}s{slot}"
            add_run(run_id, round_number, slot, lib, "scn", "all", "speed")
            process_noise = 1 + rng.gauss(0, 0.004)
            for input_name, variant, phase, base, factor in shape:
                for sample in range(5):
                    # One disturbed, slow sample in the very first process
                    flagged = run_id == "r00s0" and sample == 0 and variant == "add_join@typical"
                    value = base * (factor if lib == "main" else 1.0) * process_noise * (1 + rng.gauss(0, 0.002))
                    add_sample(run_id, lib, input_name, variant, phase, sample, value * (3 if flagged else 1), flagged)

    # A skipped run and a failed one
    add_run("skip1", 0, 9, "v2.3.0", "bg-typical", "replay", "speed", 10, "band too wide")
    add_run("fail1", 0, 10, "main", "bg-typical", "replay", "speed", 6)

    # Latency, memory and labels runs
    add_run("lat1", 0, 11, "main", "bg-typical", "replay", "latency")
    add_run("mem1", 0, 12, "main", "bg-typical", "replay", "memory")
    add_run("lab1", 0, 13, "main", "bg-typical", "replay", "labels")

    write_csv(os.path.join(path, "runs.csv"), run_header, runs)
    write_csv(os.path.join(path, "samples.csv"), sample_header, samples)

    write_csv(os.path.join(path, "latency", "lat1.pct.csv"), ["kind", "repeat", "n", "p50", "p90", "p99", "p999",
                                                              "p9999", "max"],
              [[kind, repeat, 1000, 10, 20, 40, 100, 300, 900] for kind in range(5) for repeat in range(2)])
    write_csv(os.path.join(path, "latency", "lat1.slow.csv"), ["index", "kind", "r0", "r1", "recurs", "alloc"],
              [[2, 0, 900, 950, 1, 1], [3, 1, 800, 700, 0, 0], [5, 0, 1000, 990, 1, 1], [7, 4, 600, 650, 0, 0]])
    with open(os.path.join(path, "latency", "lat1.meta.json"), "w") as file:
        json.dump({"unit": "cycles", "overhead": 2, "stride": 64, "repeats": 2, "ops": 8, "truncated": False}, file)
    write_csv(os.path.join(path, "latency", "lat1.hist.csv"), ["kind", "repeat", "lo", "hi", "count"], [[0, 0, 0, 8, 5]])
    write_csv(os.path.join(path, "memory", "mem1.csv"),
              ["op", "ticks", "footprint", "new_calls", "new_bytes", "delete_calls", "live_bytes", "resting"],
              [[op * 100000, 0, 1048576 * (10 + op), 0, 0, 0, 0, 0] for op in range(5)])
    # Op 2 allocates and moves the window, op 3 is a plain two-trade op, op 5 makes a pool chunk
    with open(os.path.join(path, "labels", "lab1.u8"), "wb") as file:
        file.write(bytes([0, 0, 0b11, 0b10000000, 0, 0b1001000, 0, 0b0010000, 0, 0]))
    return path


class StatisticsTest(unittest.TestCase):
    def test_sign_ci_pinned_on_fixed_vectors(self):
        for n, k in [(6, 0), (12, 2), (24, 7)]:
            values = [1 + 0.01 * (index - n // 2) for index in range(n)]
            ratio, lo, hi = report.sign_ci([math.log(value) for value in values])
            self.assertAlmostEqual(lo, values[k])
            self.assertAlmostEqual(hi, values[n - 1 - k])
            self.assertAlmostEqual(ratio, math.exp(sorted(math.log(value) for value in values)[n // 2 - 1] / 2
                                                   + sorted(math.log(value) for value in values)[n // 2] / 2))

    def test_sign_ci_ignores_input_order(self):
        logs = [math.log(1 + 0.01 * index) for index in range(12)]
        self.assertEqual(report.sign_ci(logs), report.sign_ci(logs[::-1]))

    def test_verdict_rule(self):
        self.assertEqual(report.verdict(1.02, 1.05), "slower")
        self.assertEqual(report.verdict(0.95, 0.985), "faster")
        self.assertEqual(report.verdict(0.995, 1.015), "run more")
        self.assertEqual(report.verdict(0.996, 1.006), "equal")
        self.assertEqual(report.verdict(1.002, 1.008), "equal")

    def test_percent_text(self):
        self.assertEqual(report.percent(1.031), "+3.1%")
        self.assertEqual(report.percent(0.95), "-5.0%")

    def test_false_positives_on_aa_data_stay_under_five_percent(self):
        rng = random.Random(3)
        values = [20 * (1 + rng.gauss(0, 0.004)) for _ in range(48)]
        rate = report.false_positives(values, 12, [0, 0.01], trials=500)
        self.assertLess(rate[0.01], 0.05)
        self.assertGreater(rate[0], rate[0.01])

    def test_disturbed_rule(self):
        clean = {"pcycles": 100, "cycles": 100, "cpu_ns": 1000, "ns": 1000, "cpu0": 5, "cpu1": 6}
        self.assertFalse(report.is_disturbed(clean))
        self.assertTrue(report.is_disturbed(dict(clean, pcycles=99)))
        self.assertTrue(report.is_disturbed(dict(clean, cpu_ns=980)))
        self.assertFalse(report.is_disturbed(dict(clean, cpu_ns=995)))
        self.assertTrue(report.is_disturbed(dict(clean, cpu0=2)))
        self.assertTrue(report.is_disturbed(dict(clean, cpu1=0)))
        self.assertFalse(report.is_disturbed(dict(clean, cpu0=2), e_cores=set()))

    def test_slow_rows_join_with_labels(self):
        labels = bytes([0, 1, 2, 3])
        rows = [{"index": "1"}, {"index": "3"}, {"index": "9"}]
        joined = report.join_slow_labels(rows, labels)
        self.assertEqual([byte for _, byte in joined], [1, 3, 0])


class SessionTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.session = make_session(self.temp.name)
        self.out = os.path.join(self.temp.name, "out")

    def run_report(self, *extra):
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(report.main([self.session, "--out", self.out, *extra]), 0)

    def read(self, name):
        with open(os.path.join(self.out, name)) as file:
            return file.read()

    def test_verdicts_list_slower_first_with_plain_text(self):
        self.run_report()
        text = self.read("verdicts.md")

        self.assertIn("slower", text)
        rows = [line for line in text.splitlines() if line.startswith("| ") and "->" in line]
        self.assertIn("add_join@typical do", rows[0])
        self.assertRegex(rows[0], r"\+[45]\.\d% slower")
        self.assertIn("## Slower (1)", text)
        self.assertTrue(any("equal within noise" in row for row in rows[1:]))
        self.assertEqual(sum(" slower |" in row for row in rows), 2)  # the Slower block and its own input
        self.assertNotIn("calibration", text)

    def test_every_text_output_is_written(self):
        self.run_report("--aa")
        for name in ["verdicts.md", "health.md", "causes_bg-typical.md"]:
            self.assertTrue(os.path.exists(os.path.join(self.out, name)), name)

        health = self.read("health.md")
        self.assertIn("band too wide", health)
        self.assertIn("Calibration loop", health)
        self.assertIn("A/A false positives", health)
        self.assertIn("/", health)

    def test_causes_join_slow_rows_with_labels(self):
        self.run_report()
        text = self.read("causes_bg-typical.md")

        self.assertIn("4 slow rows, 2 slower", text)
        allocation = [line for line in text.splitlines() if line.startswith("| allocation")][0]
        self.assertIn("| 1 | 25.0% |", allocation)  # op 2 only: op 3 has no bit0
        self.assertIn("| 1 | 25.0% | 1 | 50.0% | 10.0% |", [line for line in text.splitlines() if line.startswith("| window move")][0])

    def test_disturbed_samples_are_counted_and_left_out_of_the_second_view(self):
        self.run_report()
        health = self.read("health.md")
        self.assertIn("| 2/600 |", health)  # add_join do and undo, first sample of the first process
        self.assertIn("without disturbed", self.read("verdicts.md"))

    def test_summary_json_schema(self):
        summary = os.path.join(self.temp.name, "results", "synthetic.json")
        self.run_report("--summary", summary, "--label", "synthetic")
        with open(summary) as file:
            data = json.load(file)

        self.assertEqual(data["schema"], report.SUMMARY_SCHEMA)
        self.assertEqual(data["label"], "synthetic")
        self.assertEqual(data["sessions"], ["2026-11-28-120000"])
        first = data["comparisons"][0]
        for field in ["input", "variant", "phase", "base", "new", "rounds", "base_ns_per_op", "ratio", "lo", "hi",
                      "verdict", "without_disturbed"]:
            self.assertIn(field, first)
        self.assertEqual(first["verdict"], "slower")
        self.assertEqual(first["rounds"], ROUNDS)
        self.assertEqual({row["lib"] for row in data["speeds"]}, {"v2.3.0", "main"})

    def test_summary_without_label_is_refused(self):
        self.assertEqual(report.main([self.session, "--out", self.out, "--summary", "x.json"]), 1)

    def test_missing_session_files_are_refused(self):
        self.assertEqual(report.main([self.temp.name]), 1)

    @unittest.skipUnless(HAS_MATPLOTLIB, "matplotlib is not installed")
    def test_every_plot_is_written(self):
        self.run_report()
        for name in ["scenarios.png", "health.png", "speed_day_scn.png", "speed_day_bg-typical.png",
                     "latency_bg-typical.png", "memory_bg-typical.png"]:
            path = os.path.join(self.out, name)
            self.assertTrue(os.path.getsize(path) > 1000, name)

    def test_no_slowdown_gives_no_slower_row(self):
        flat_root = os.path.join(self.temp.name, "flat")
        os.makedirs(flat_root)
        flat = make_session(flat_root, slower_by=1.0)
        with contextlib.redirect_stdout(io.StringIO()):
            report.main([flat, "--out", os.path.join(flat_root, "out")])

        with open(os.path.join(flat_root, "out", "verdicts.md")) as file:
            rows = [line for line in file if "->" in line]
        self.assertTrue(rows)
        self.assertFalse(any(" slower |" in row for row in rows))


if __name__ == "__main__":
    unittest.main()
