import csv
import json
import os
import random
import stat
import sys
import tempfile
import unittest
from collections import Counter
from types import SimpleNamespace

import run_session
from run_session import PlanError

FAKE_DRIVER = """#!{python}
import json, sys
arguments = sys.argv[1:]
lib = arguments[arguments.index("--lib") + 1]
if "--info" in arguments:
    print(json.dumps({{"abi": 1, "name": "fake", "commit": "abc", "api": "3", "flags": "-O3", "caps": 7}}))
    sys.exit(0)
code = 10 if lib.endswith("L01.{extension}") and "--mode" in arguments and arguments[arguments.index("--mode") + 1] == "check" else 0
print("noise before the result")
print(json.dumps({{"status": "skipped" if code else "ok", "code": code, "reason": "too wide" if code else "",
        "lib": "fake", "mode": "x", "ops": 1000, "checksum": 12345, "checksum_ok": 1, "mismatches": 0,
        "peak_footprint_mb": 12.5, "new_calls": 3, "new_bytes": 96, "user_s": 0.5, "system_s": 0.1,
        "cycles": 10, "pcycles": 10, "instructions": 20}}))
sys.exit(code)
"""


def small_plan(libs: list, **extra) -> dict:
    plan = {"name": "test", "libs": libs, "rounds": 3, "seed": 5,
            "inputs": [{"name": "stream", "file": "stream.rpl", "passes": ["check", "speed", "memory"]}]}
    plan.update(extra)
    return plan


class RunOrder(unittest.TestCase):
    def speed_runs(self, names: list[str], rounds: int) -> list:
        plan = run_session.validate_plan(small_plan(names, rounds=rounds))
        return [run for run in run_session.build_run_list(plan) if run.mode == "speed"]

    def test_two_libraries_are_mirrored(self):
        runs = self.speed_runs(["a", "b"], 4)
        for round_number in range(1, 5):
            order = [run.lib for run in runs if run.round == round_number]
            self.assertEqual(len(order), 4)
            self.assertEqual(order, order[::-1])

    def test_seven_libraries_are_mirrored_and_counted(self):
        names = [f"lib{number}" for number in range(7)]
        runs = self.speed_runs(names, 12)
        for round_number in range(1, 13):
            order = [run.lib for run in runs if run.round == round_number]
            self.assertEqual(order, order[::-1])
            self.assertEqual(sorted(order[:7]), sorted(names))
        counts = Counter(run.lib for run in runs)
        self.assertEqual(set(counts.values()), {24})

    def test_linear_drift_cancels(self):
        names = [f"lib{number}" for number in range(7)]
        runs = self.speed_runs(names, 6)
        for round_number in range(1, 7):
            positions = {}
            for position, run in enumerate(run for run in runs if run.round == round_number):
                positions[run.lib] = positions.get(run.lib, 0) + position
            self.assertEqual(len(set(positions.values())), 1)

    def test_the_same_seed_gives_the_same_order(self):
        plan = run_session.validate_plan(small_plan(["a", "b", "c"]))
        self.assertEqual(run_session.build_run_list(plan), run_session.build_run_list(plan))

    def test_passes_come_in_order(self):
        plan = run_session.validate_plan(small_plan(["a", "b"]))
        modes = [run.mode for run in run_session.build_run_list(plan)]
        self.assertEqual(modes, ["check"] * 2 + ["speed"] * 12 + ["memory"] * 2)

    def test_pipe_input_runs_once_per_process_and_library(self):
        plan = small_plan(["a", "b", "c"], inputs=[
            {"name": "long", "pipe": ["gen"], "passes": ["speed", "memory"], "processes": 3}])
        runs = run_session.build_run_list(run_session.validate_plan(plan))
        speed = Counter(run.lib for run in runs if run.mode == "speed")
        self.assertEqual(speed, {"a": 3, "b": 3, "c": 3})

    def test_labels_pass_uses_the_labels_library(self):
        plan = small_plan(["a"], labels_lib="a-labels")
        plan["inputs"][0]["passes"].append("labels")
        runs = run_session.build_run_list(run_session.validate_plan(plan))
        self.assertEqual(runs[-1].lib, "a-labels")
        self.assertEqual(runs[-1].mode, "labels")

    def test_labels_library_with_a_window(self):
        plan = small_plan(["a"], labels_lib={"name": "labels@131072", "lib": "a-labels", "window": 131072})
        plan["inputs"][0]["passes"].append("labels")
        plan = run_session.validate_plan(plan)
        runs = run_session.build_run_list(plan)
        self.assertEqual(runs[-1].lib, "labels@131072")

        command = run_session.driver_command(plan, "/d", "/l/L01.so", plan["labels_lib"], runs[-1],
                                             plan["inputs"][0], "/o", "id")
        self.assertEqual(command[command.index("--window") + 1], "131072")
        self.assertIn("labels@131072", run_session.session_names(plan))

    def test_labels_library_window_is_checked(self):
        plan = small_plan(["a"], labels_lib={"name": "big", "window": run_session.MAX_WINDOW * 2})
        with self.assertRaises(run_session.PlanError):
            run_session.validate_plan(plan)


class PlanValidation(unittest.TestCase):
    def test_a_good_plan_gets_its_defaults(self):
        plan = run_session.validate_plan(small_plan(["v2.3.0", "main"]))
        self.assertEqual(plan["compare"], [["v2.3.0", "main"]])
        self.assertEqual(plan["max_footprint_mb"], 2048)

    def test_the_default_comparisons(self):
        names = ["v2.2.1", "v2.3.0", "main", "patch-g1"]
        self.assertEqual(run_session.default_compare(names),
                [["v2.2.1", "v2.3.0"], ["v2.3.0", "main"], ["main", "patch-g1"]])

    def test_bad_plans_are_refused(self):
        bad = [
            {"name": "x", "libs": ["a"]},
            small_plan([]),
            small_plan(["a", "a"]),
            small_plan(["a"], rounds=0),
            small_plan([{"name": "a", "window": 524288}]),
            small_plan(["a"], compare=[["a", "z"]]),
            small_plan(["a"], inputs=[{"name": "i"}]),
            small_plan(["a"], inputs=[{"name": "i", "file": "f", "pipe": ["g"]}]),
            small_plan(["a"], inputs=[{"name": "i", "scenario": "all@typical"}]),
            small_plan(["a"], inputs=[{"name": "i", "file": "f", "passes": ["warp"]}]),
            small_plan(["a"], inputs=[{"name": "i", "pipe": ["g"], "passes": ["check"]}]),
            small_plan(["a"], inputs=[{"name": "i", "file": "f", "passes": ["labels"]}]),
            small_plan(["a"], inputs=[{"name": "i", "file": "f"}, {"name": "i", "file": "g"}]),
            small_plan(["a"], inputs=[{"name": "i", "file": "f", "samples": 0}]),
            small_plan(["a"], inputs=[{"name": "i", "file": "f", "samples": -1}]),
            small_plan(["a"], inputs=[{"name": "i", "file": "f", "samples": "2"}]),
            small_plan(["a"], inputs=[{"name": "i", "file": "f", "samples": 2.5}]),
        ]
        for plan in bad:
            with self.assertRaises(PlanError, msg=str(plan)):
                run_session.validate_plan(plan)

    def test_window_at_the_limit_is_accepted(self):
        plan = run_session.validate_plan(small_plan([{"name": "a", "window": 262144}]))
        self.assertEqual(plan["libs"][0]["window"], 262144)

    def test_shipped_plans_are_valid(self):
        folder = os.path.join(os.path.dirname(os.path.abspath(__file__)), "plans")
        for name in ["smoke", "quick", "short", "full", "noise", "window", "patches"]:
            plan = run_session.load_plan(os.path.join(folder, f"{name}.json"))
            runs = run_session.build_run_list(plan)
            self.assertGreater(len(runs), 0, name)

    def test_the_quick_plan(self):
        folder = os.path.join(os.path.dirname(os.path.abspath(__file__)), "plans")
        plan = run_session.load_plan(os.path.join(folder, "quick.json"))
        self.assertEqual([lib["name"] for lib in plan["libs"]], ["v2.3.1", "main"])
        self.assertEqual(plan["rounds"], 6)
        for entry in plan["inputs"]:
            if "scenario" in entry:
                self.assertEqual(entry["samples"], 2)
        runs = run_session.build_run_list(plan)
        self.assertEqual(len(runs), 130)
        self.assertEqual(Counter(run.mode for run in runs), {"check": 10, "speed": 120})

    def test_variables_are_expanded(self):
        text = run_session.expand("${PATCHES}/g1.diff", {"PATCHES": "/p"})
        self.assertEqual(text, "/p/g1.diff")


class Results(unittest.TestCase):
    def test_the_json_line_becomes_fields(self):
        text = 'noise\n{"status":"ok","code":0,"reason":"","ops":5,"checksum":9,"checksum_ok":1,"mismatches":0,' \
               '"peak_footprint_mb":1.5,"new_calls":2,"new_bytes":3,"user_s":0.1,"system_s":0.2,"cycles":4,' \
               '"pcycles":5,"instructions":6}\n'
        fields = run_session.parse_result(text, 0)
        self.assertEqual(fields["ops"], 5)
        self.assertEqual(fields["checksum_ok"], 1)
        self.assertEqual(fields["peak_footprint_mb"], 1.5)

    def test_exit_ten_is_skipped(self):
        text = '{"status":"skipped","code":10,"reason":"band too wide"}'
        fields = run_session.parse_result(text, 10)
        self.assertEqual(fields["status"], "skipped")
        self.assertEqual(fields["reason"], "band too wide")

    def test_no_json_is_a_crash(self):
        fields = run_session.parse_result("", 139)
        self.assertEqual(fields["status"], "crashed")

    def test_the_driver_command(self):
        plan = run_session.validate_plan(small_plan([{"name": "a@16384", "lib": "a", "window": 16384}]))
        entry = {"name": "s", "scenario": "all@large", "background": "bg-large.rpl", "ops_per_sample": 2000,
                 "samples": 3}
        run = run_session.Run(1, 1, 0, "a@16384", "s", "speed")
        command = run_session.driver_command(plan, "/d", "/l/L00.so", plan["libs"][0], run, entry, "/o", "id")
        for pair in (["--scenario", "all@large"], ["--window", "16384"], ["--input", "bg-large.rpl"],
                     ["--ops-per-sample", "2000"], ["--samples", "3"]):
            at = command.index(pair[0])
            self.assertEqual(command[at:at + 2], pair)

    def test_samples_go_to_speed_runs_only(self):
        plan = run_session.validate_plan(small_plan(["a"]))
        entry = {"name": "s", "scenario": "all@large", "background": "bg-large.rpl", "samples": 3}
        run = run_session.Run(1, 0, 0, "a", "s", "check")
        command = run_session.driver_command(plan, "/d", "/l/L00.so", plan["libs"][0], run, entry, "/o", "id")
        self.assertNotIn("--samples", command)

    def test_no_samples_leaves_the_driver_default(self):
        plan = run_session.validate_plan(small_plan(["a"]))
        entry = {"name": "s", "scenario": "all@large", "background": "bg-large.rpl"}
        run = run_session.Run(1, 1, 0, "a", "s", "speed")
        command = run_session.driver_command(plan, "/d", "/l/L00.so", plan["libs"][0], run, entry, "/o", "id")
        self.assertNotIn("--samples", command)


class EndToEnd(unittest.TestCase):
    def test_a_session_with_a_fake_driver(self):
        with tempfile.TemporaryDirectory() as scratch:
            extension = "dylib" if sys.platform == "darwin" else "so"
            driver = os.path.join(scratch, "driver.py")
            with open(driver, "w") as file:
                file.write(FAKE_DRIVER.format(python=sys.executable, extension=extension))
            os.chmod(driver, os.stat(driver).st_mode | stat.S_IXUSR)

            lib_dir = os.path.join(scratch, "libs")
            inputs_dir = os.path.join(scratch, "inputs")
            os.makedirs(lib_dir)
            os.makedirs(inputs_dir)
            for name in ["a", "b"]:
                with open(run_session.library_path(lib_dir, name), "w") as file:
                    file.write("x")
            with open(os.path.join(inputs_dir, "stream.rpl"), "wb") as file:
                file.write(b"\0" * 300)

            plan_path = os.path.join(scratch, "plan.json")
            with open(plan_path, "w") as file:
                json.dump(small_plan(["a", "b"], rounds=2), file)

            out = os.path.join(scratch, "out")
            code = run_session.main([plan_path, "--out", out, "--force", "--caffeinated", "--driver", driver,
                                     "--lib-dir", lib_dir, "--inputs-dir", inputs_dir])
            self.assertEqual(code, 0)

            folder = os.path.join(out, os.listdir(out)[0])
            with open(os.path.join(folder, "runs.csv"), newline="") as file:
                rows = list(csv.DictReader(file))
            self.assertEqual(list(rows[0].keys()), run_session.RUN_COLUMNS)

            # Library b is skipped in the check pass, so it takes no later run
            skipped = [row for row in rows if row["exit_code"] == "10"]
            self.assertEqual([row["lib"] for row in skipped], ["b"])
            self.assertEqual(skipped[0]["reason"], "too wide")
            self.assertEqual({row["lib"] for row in rows if row["mode"] != "check"}, {"a"})
            self.assertEqual(len([row for row in rows if row["mode"] == "speed"]), 4)
            self.assertEqual(rows[-1]["ops"], "1000")

            with open(os.path.join(folder, "session.json")) as file:
                meta = json.load(file)
            self.assertEqual([lib["name"] for lib in meta["libs"]], ["a", "b"])
            self.assertEqual(meta["libs"][0]["commit"], "abc")
            self.assertEqual(meta["plan"]["compare"], [["a", "b"]])
            self.assertIn("e_cores", meta["machine"])
            self.assertEqual(meta["status"], "finished")
            self.assertTrue(os.path.exists(os.path.join(folder, "progress.log")))
            self.assertEqual(meta["inputs"][0]["name"], "stream")

    def test_a_dry_run_runs_nothing(self):
        with tempfile.TemporaryDirectory() as scratch:
            plan_path = os.path.join(scratch, "plan.json")
            with open(plan_path, "w") as file:
                json.dump(small_plan(["a", "b"]), file)
            out = os.path.join(scratch, "out")
            code = run_session.main([plan_path, "--out", out, "--dry-run"])
            self.assertEqual(code, 0)
            self.assertFalse(os.path.exists(out))


if __name__ == "__main__":
    unittest.main()
