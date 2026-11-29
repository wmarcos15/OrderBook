import hashlib
import importlib.util
import io
import os
import tempfile
import unittest

# Load the script next to this file (python -I leaves the directory off the path)
SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "make_tables.py")
spec = importlib.util.spec_from_file_location("make_tables", SCRIPT)
make_tables = importlib.util.module_from_spec(spec)
spec.loader.exec_module(make_tables)

def counts(length: int, start: int = 1) -> str:
    return " ".join(str(start + position) for position in range(length))

def fixture_lines(group: str = "top20") -> list[str]:
    lines = ["messages 100", "mix.regular A:1 D:2", f"{group}given QQQ NVDA"]
    for key, expected in make_tables.KEYS:
        if key in make_tables.DERIVED or key == "addSize.top":
            continue
        lines.append(f"{group}.{key} {counts(expected)}")
    lines += [
        f"{group}.addSize.top 100:50 10:30 40:20",
        f"{group}.rm.D.empties 10",
        f"{group}.rm.D.not 90",
        f"{group}.rm.X.empties 0",
        f"{group}.rm.X.not 7",
        "all.trans.0 1 2 3 4 5 6 7 8",
    ]
    return lines

def write_flow(directory: str, lines: list[str], day: str = "itch-2025-12-08") -> str:
    folder = os.path.join(directory, day, "results-flow")
    os.makedirs(folder)
    path = os.path.join(folder, "flow.txt")
    with open(path, "w") as file:
        file.write("\n".join(lines) + "\n")
    return path

def table_of(path: str, group: str = "top20") -> str:
    out = io.StringIO()
    make_tables.write_table(path, group, make_tables.day_from_path(path), out)
    return out.getvalue()

class MakeTablesTest(unittest.TestCase):
    def test_parse_flow_keeps_only_the_group(self):
        values = make_tables.parse_flow(fixture_lines(), "top20")

        self.assertEqual(values["trans.0"], counts(8).split())
        self.assertNotIn("given", values)
        self.assertEqual(make_tables.parse_flow(fixture_lines(), "all")["trans.0"], "1 2 3 4 5 6 7 8".split())

    def test_table_has_header_and_every_key_in_order(self):
        with tempfile.TemporaryDirectory() as directory:
            path = write_flow(directory, fixture_lines())
            lines = table_of(path).splitlines()

            with open(path, "rb") as file:
                sha = hashlib.sha256(file.read()).hexdigest()
            self.assertEqual(lines[0], f"# source flow.txt sha256={sha} day=2025-12-08 group=top20 tool=itch_flow")
            self.assertEqual([line.split()[0] for line in lines[1:]], [key for key, _ in make_tables.KEYS])

    def test_mix_is_made_from_the_removal_counts(self):
        with tempfile.TemporaryDirectory() as directory:
            lines = table_of(write_flow(directory, fixture_lines())).splitlines()

            self.assertIn("mix.D 100", lines)
            self.assertIn("mix.X 7", lines)

    def test_missing_key_is_rejected(self):
        lines = [line for line in fixture_lines() if not line.startswith("top20.xShare ")]

        with self.assertRaises(ValueError):
            make_tables.build_table(make_tables.parse_flow(lines, "top20"))

    def test_wrong_count_is_rejected(self):
        lines = fixture_lines() + ["top20.uMove 1 2 3"]

        with self.assertRaises(ValueError):
            make_tables.build_table(make_tables.parse_flow(lines, "top20"))

    def test_compare_of_identical_tables_is_zero(self):
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "table.txt")
            with open(path, "w") as file:
                file.write(table_of(write_flow(directory, fixture_lines())))
            table = make_tables.read_table(path)

            result = make_tables.compare_tables(table, table)

            self.assertTrue(result)
            self.assertTrue(all(distance == 0 for _, distance in result))

    def test_total_variation_of_disjoint_tables_is_one(self):
        self.assertEqual(make_tables.total_variation({"a": 1}, {"b": 5}), 1.0)
        self.assertEqual(make_tables.total_variation({"a": 1, "b": 1}, {"a": 1, "b": 3}), 0.25)

if __name__ == "__main__":
    unittest.main()
