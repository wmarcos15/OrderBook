import importlib.util
import json
import os
import tempfile
import unittest

import plot
import report

HAS_MATPLOTLIB = importlib.util.find_spec("matplotlib") is not None


def speed(input_name: str, variant: str, phase: int, lib: str, ns: float) -> dict:
    return {"input": input_name, "variant": variant, "phase": phase, "lib": lib, "processes": 12,
            "median_ns_per_op": ns}


def make_summary() -> dict:
    """Three libraries; the middle one could not run the NVDA day"""
    return {
        "schema": report.SUMMARY_SCHEMA,
        "label": "test",
        "libraries": [{"name": "v1", "lib": "v1", "window": 0}, {"name": "v2", "lib": "v2", "window": 0},
                      {"name": "v3", "lib": "v3", "window": 0}],
        "comparisons": [],
        "speeds": [
            speed("itch-2025-nvda.rpl", "replay", 0, "v1", 110.0),
            speed("itch-2025-nvda.rpl", "replay", 0, "v3", 18.0),
            speed("gen-typical-drift0.rpl", "replay", 0, "v1", 150.0),
            speed("gen-typical-drift0.rpl", "replay", 0, "v2", 21.0),
            speed("gen-typical-drift0.rpl", "replay", 0, "v3", 23.0),
            speed("bg-typical.rpl", "add_join@typical", 1, "v1", 68.0),
            speed("bg-typical.rpl", "add_join@typical", 2, "v1", 40.0),
            speed("bg-typical.rpl", "add_join@typical", 1, "v3", 9.0),
        ],
    }


def make_day_summary(times: dict[str, float]) -> dict:
    """A summary with the releases day only: ns per operation by library"""
    return dict(make_summary(), speeds=[speed(plot.RELEASES_INPUT, "replay", 0, lib, ns) for lib, ns in times.items()])


# --------------------------
# Reading the summary
# --------------------------


class ReadingTest(unittest.TestCase):
    def test_library_order_follows_the_plan(self):
        self.assertEqual(plot.library_order(make_summary()), ["v1", "v2", "v3"])

    def test_medians_only_has_the_libraries_that_ran(self):
        self.assertEqual(plot.medians(make_summary(), "itch-2025-nvda.rpl", "replay", 0), {"v1": 110.0, "v3": 18.0})

    def test_medians_keeps_the_phases_apart(self):
        self.assertEqual(plot.medians(make_summary(), "bg-typical.rpl", "add_join@typical", 2), {"v1": 40.0})

    def test_medians_of_a_missing_input_is_empty(self):
        self.assertEqual(plot.medians(make_summary(), "missing.rpl", "replay", 0), {})

    def test_engine_medians_joins_the_summaries(self):
        summaries = [make_day_summary({"v1.0.0": 110.0}), make_day_summary({"v3": 18.0})]
        self.assertEqual(plot.engine_medians(summaries), {"v1.0.0": 110.0, "v3": 18.0})

    def test_engine_medians_keeps_the_first_summary_of_a_library(self):
        summaries = [make_day_summary({"v2.3.1": 17.0}), make_day_summary({"v2.3.1": 19.0})]
        self.assertEqual(plot.engine_medians(summaries), {"v2.3.1": 17.0})

    def test_load_summary_rejects_another_schema(self):
        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, "summary.json")
            with open(path, "w") as file:
                json.dump(dict(make_summary(), schema=report.SUMMARY_SCHEMA + 1), file)
            with self.assertRaises(ValueError):
                plot.load_summary(path)


# --------------------------
# Drawing
# --------------------------


@unittest.skipUnless(HAS_MATPLOTLIB, "matplotlib is not installed")
class DrawingTest(unittest.TestCase):
    def setUp(self):
        self.plt = report.load_pyplot()
        self.root = tempfile.TemporaryDirectory()
        self.addCleanup(self.root.cleanup)

    def test_releases_writes_a_file(self):
        path = os.path.join(self.root.name, "releases.png")
        summaries = [make_day_summary({"v1.0.0": 110.0, "v2.3.1": 17.0}), make_day_summary({"v3": 18.0})]
        self.assertTrue(plot.plot_releases(self.plt, summaries, path))
        self.assertGreater(os.path.getsize(path), 0)

    def test_releases_without_the_day_writes_nothing(self):
        path = os.path.join(self.root.name, "releases.png")
        self.assertFalse(plot.plot_releases(self.plt, [make_day_summary({})], path))
        self.assertFalse(os.path.exists(path))

    def test_operations_writes_a_file(self):
        path = os.path.join(self.root.name, "operations.png")
        self.assertTrue(plot.plot_operations(self.plt, make_summary(), "v1", "v3", path))
        self.assertGreater(os.path.getsize(path), 0)

    def test_operations_needs_both_libraries(self):
        path = os.path.join(self.root.name, "operations.png")
        self.assertFalse(plot.plot_operations(self.plt, make_summary(), "v2", "v3", path))
        self.assertFalse(os.path.exists(path))


if __name__ == "__main__":
    unittest.main()
