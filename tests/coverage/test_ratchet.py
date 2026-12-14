#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Contract tests for tools/coverage/ratchet.py.

The rules come from tools/coverage/README.md, not from the code:
- a file belongs to exactly one area: a gstelements element, another library,
  src/bindings or src/service-maker; other files are not judged;
- an area below its baseline by more than the tolerance fails, and so does a
  baseline area missing from the report; a new area does not fail;
- --update only raises, adds new areas, and lowers only with --allow-lower;
- the baseline stores values rounded down to two decimals.
"""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "tools/coverage/ratchet.py"
sys.path.insert(0, str(TOOL.parent))
import ratchet  # noqa: E402


def report(files: dict[str, tuple[int, int]]) -> str:
    """gcovr Cobertura XML: filename -> (covered lines, instrumented lines)."""
    classes = []
    for name, (hit, total) in files.items():
        lines = "".join(
            f'<line number="{n + 1}" hits="{1 if n < hit else 0}" branch="false"/>'
            for n in range(total)
        )
        # gcovr repeats some lines under <methods>; here only the covered ones,
        # so counting them twice would change the percentage.
        method_lines = "".join(
            f'<line number="{n + 1}" hits="1" branch="false"/>' for n in range(hit)
        )
        classes.append(
            f'<class name="{name}" filename="{name}" line-rate="0" branch-rate="0" '
            f'complexity="0"><methods><method name="f" signature="" line-rate="0" '
            f'branch-rate="0" complexity="0"><lines>{method_lines}</lines></method></methods>'
            f"<lines>{lines}</lines></class>"
        )
    return (
        '<?xml version="1.0"?><coverage line-rate="0" branch-rate="0" version="gcovr">'
        f'<sources><source>.</source></sources><packages><package name="p" line-rate="0" '
        f'branch-rate="0" complexity="0"><classes>{"".join(classes)}</classes>'
        "</package></packages></coverage>"
    )


class Areas(unittest.TestCase):
    def test_each_file_maps_to_one_area(self):
        cases = {
            "src/libs/gstelements/osd/gstnvdsosd.c": "src/libs/gstelements/osd",
            "src/libs/gstelements/mux/sub/a.c": "src/libs/gstelements/mux",
            "src/libs/gstelements/common.c": "src/libs/gstelements",
            "src/libs/nvds_meta/nvds_meta.c": "src/libs/nvds_meta",
            "src/libs/tracker/iou/x.cpp": "src/libs/tracker",
            "src/bindings/pyds_lite/a.c": "src/bindings",
            "src/service-maker/sources/b.cpp": "src/service-maker",
        }
        for path, area in cases.items():
            with self.subTest(path=path):
                self.assertEqual(ratchet.area(path), area)

    def test_files_outside_the_trees_are_not_judged(self):
        for path in ("src/apps/x.c", "tests/libs/y.c", "src/libs", "includes/nvdsmeta.h"):
            with self.subTest(path=path):
                self.assertIsNone(ratchet.area(path))


class Check(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())

    def run_tool(self, files, baseline, *args):
        xml = self.dir / "coverage.xml"
        xml.write_text(report(files))
        base = self.dir / "baseline.json"
        base.write_text(json.dumps({"environment": "test", "areas": baseline}))
        proc = subprocess.run(
            [sys.executable, str(TOOL), "--xml", str(xml), "--baseline", str(base), *args],
            capture_output=True,
            text=True,
        )
        return proc, json.loads(base.read_text())

    def test_equal_or_higher_passes(self):
        proc, _ = self.run_tool(
            {"src/libs/a/x.c": (50, 100), "src/libs/b/y.c": (90, 100)},
            {"src/libs/a": 50.0, "src/libs/b": 80.0},
        )
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def test_drop_beyond_tolerance_fails_and_names_the_area(self):
        proc, _ = self.run_tool({"src/libs/a/x.c": (49, 100)}, {"src/libs/a": 50.0})
        self.assertEqual(proc.returncode, 1)
        self.assertIn("src/libs/a", proc.stdout)

    def test_drop_within_tolerance_passes(self):
        proc, _ = self.run_tool(
            {"src/libs/a/x.c": (998, 1000)}, {"src/libs/a": 100.0}, "--tolerance", "0.25"
        )
        self.assertEqual(proc.returncode, 0, proc.stdout)
        proc, _ = self.run_tool(
            {"src/libs/a/x.c": (997, 1000)}, {"src/libs/a": 100.0}, "--tolerance", "0.25"
        )
        self.assertEqual(proc.returncode, 1)

    def test_one_area_gain_does_not_hide_another_area_loss(self):
        proc, _ = self.run_tool(
            {"src/libs/a/x.c": (100, 100), "src/libs/b/y.c": (10, 100)},
            {"src/libs/a": 50.0, "src/libs/b": 50.0},
        )
        self.assertEqual(proc.returncode, 1)
        self.assertIn("src/libs/b", proc.stdout)

    def test_missing_baseline_area_fails(self):
        proc, _ = self.run_tool(
            {"src/libs/a/x.c": (5, 10)}, {"src/libs/a": 50.0, "src/libs/gone": 10.0}
        )
        self.assertEqual(proc.returncode, 1)
        self.assertIn("src/libs/gone", proc.stdout)

    def test_new_area_passes_and_is_listed(self):
        proc, _ = self.run_tool(
            {"src/libs/a/x.c": (5, 10), "src/libs/new/z.c": (1, 10)}, {"src/libs/a": 50.0}
        )
        self.assertEqual(proc.returncode, 0, proc.stdout)
        self.assertIn("src/libs/new", proc.stdout)

    def test_area_counts_lines_across_its_files(self):
        proc, _ = self.run_tool(
            {"src/libs/a/x.c": (10, 10), "src/libs/a/y.c": (0, 30)},
            {"src/libs/a": 25.0},
        )
        self.assertEqual(proc.returncode, 0, proc.stdout)
        proc, _ = self.run_tool(
            {"src/libs/a/x.c": (10, 10), "src/libs/a/y.c": (0, 30)},
            {"src/libs/a": 26.0},
        )
        self.assertEqual(proc.returncode, 1)


class Update(unittest.TestCase):
    def setUp(self):
        self.check = Check()
        self.check.setUp()

    def test_update_only_raises_and_adds(self):
        proc, base = self.check.run_tool(
            {"src/libs/a/x.c": (30, 100), "src/libs/b/y.c": (90, 100), "src/bindings/z.c": (2, 3)},
            {"src/libs/a": 50.0, "src/libs/b": 80.0},
            "--update",
        )
        self.assertEqual(proc.returncode, 0, proc.stdout)
        self.assertEqual(base["areas"]["src/libs/a"], 50.0)
        self.assertEqual(base["areas"]["src/libs/b"], 90.0)
        self.assertEqual(base["areas"]["src/bindings"], 66.66)

    def test_allow_lower_lowers(self):
        _, base = self.check.run_tool(
            {"src/libs/a/x.c": (30, 100)}, {"src/libs/a": 50.0}, "--update", "--allow-lower"
        )
        self.assertEqual(base["areas"]["src/libs/a"], 30.0)

    def test_baseline_keys_are_sorted_and_environment_kept(self):
        _, base = self.check.run_tool(
            {"src/libs/z/x.c": (1, 2), "src/libs/a/y.c": (1, 2)}, {}, "--update"
        )
        self.assertEqual(list(base["areas"]), sorted(base["areas"]))
        self.assertEqual(base["environment"], "test")


class CommittedBaselines(unittest.TestCase):
    def _load(self, name: str) -> dict:
        path = ROOT / "tests/coverage" / name
        self.assertTrue(path.is_file(), f"missing baseline file {path}")
        return json.loads(path.read_text())

    def test_cpu_and_gpu_baselines_are_well_formed_and_cover_same_areas(self):
        cpu = self._load("baseline.json")
        gpu = self._load("baseline-gpu.json")
        for label, data in (("baseline.json", cpu), ("baseline-gpu.json", gpu)):
            with self.subTest(baseline=label):
                env = data.get("environment")
                self.assertIsInstance(env, str)
                self.assertTrue(env.strip())
                areas = data.get("areas")
                self.assertIsInstance(areas, dict)
                self.assertTrue(areas)
                self.assertEqual(list(areas), sorted(areas))
                for area, pct in areas.items():
                    self.assertIsInstance(pct, (int, float), f"{label}:{area}")
                    self.assertGreaterEqual(pct, 0.0, f"{label}:{area}")
                    self.assertLessEqual(pct, 100.0, f"{label}:{area}")
                    self.assertEqual(pct, ratchet.floor2(pct), f"{label}:{area}")
        self.assertEqual(set(cpu["areas"]), set(gpu["areas"]))

    def test_coverage_script_supports_custom_baseline_and_negative_hits(self):
        script = (ROOT / "scripts/coverage.sh").read_text()
        self.assertIn("COVERAGE_BASELINE", script)
        self.assertIn("negative_hits.warn_once_per_file", script)


if __name__ == "__main__":
    unittest.main()
