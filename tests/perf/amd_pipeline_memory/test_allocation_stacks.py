# SPDX-License-Identifier: Apache-2.0
import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path


class AllocationStackTests(unittest.TestCase):
    def test_inflight_release_and_reused_address_keep_distinct_generations(self):
        here = Path(__file__).parent
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            common = ["cc", "-std=c11", "-g", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread"]
            fixture = here / "pending_release_fixture.c"
            subprocess.run(
                [
                    *common,
                    "-DPENDING_BACKEND",
                    "-shared",
                    "-fPIC",
                    str(fixture),
                    "-o",
                    str(root / "libpending.so"),
                ],
                check=True,
                capture_output=True,
            )
            subprocess.run(
                [
                    *common,
                    str(fixture),
                    "-L" + str(root),
                    "-lpending",
                    "-Wl,-rpath," + str(root),
                    "-o",
                    str(root / "fixture"),
                ],
                check=True,
                capture_output=True,
            )
            subprocess.run(
                [
                    *common,
                    "-shared",
                    "-fPIC",
                    "-DMAINSTREAM_PERF_ALLOCATION_STACKS=1",
                    str(here.parent / "ds_parity/resource_observer.c"),
                    "-ldl",
                    "-o",
                    str(root / "observer.so"),
                ],
                check=True,
                capture_output=True,
            )
            for failure in (False, True):
                with self.subTest(failure=failure):
                    output = root / "pending.jsonl"
                    env = os.environ | {
                        "LD_PRELOAD": str(root / "observer.so"),
                        "MAINSTREAM_PERF_RESOURCES": str(output),
                    }
                    env.pop("FAIL_RELEASE", None)
                    if failure:
                        env["FAIL_RELEASE"] = "1"
                    subprocess.run([str(root / "fixture")], env=env, check=True, timeout=10)
                    rows = [json.loads(line) for line in output.read_text().splitlines()]
                    pending = []
                    for row in rows:
                        allocations = row["device_allocations"]
                        self.assertEqual(len(allocations), row["counts"]["hip_device"]["live"])
                        self.assertEqual(
                            sum(a["bytes"] for a in allocations),
                            row["counts"]["hip_device"]["units"],
                        )
                        self.assertEqual(
                            len({a["allocation_id"] for a in allocations}), len(allocations)
                        )
                        pending.extend(a for a in allocations if a["state"] == "releasing")
                        self.assertEqual(row["untracked_releases"], 0)
                    self.assertTrue(pending)
                    self.assertEqual(rows[-1]["counts"]["hip_device"]["live"], 0)
                    if failure:
                        restored = [
                            a
                            for row in rows
                            for a in row["device_allocations"]
                            if a["state"] == "active"
                        ]
                        self.assertTrue(
                            any(a["allocation_id"] == pending[0]["allocation_id"] for a in restored)
                        )
                    else:
                        both = next(
                            row["device_allocations"]
                            for row in rows
                            if len(row["device_allocations"]) == 2
                        )
                        self.assertEqual(both[0]["address"], both[1]["address"])
                        self.assertEqual({a["state"] for a in both}, {"active", "releasing"})

    def test_optional_stacks_track_live_sizes_and_callers_without_changing_totals(self):
        here = Path(__file__).parent
        shared = here.parent / "ds_parity"
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            common = ["cc", "-std=c11", "-g", "-O2", "-Wall", "-Wextra", "-Werror"]
            subprocess.run(
                [
                    *common,
                    "-shared",
                    "-fPIC",
                    str(shared / "fixtures/resource_observer_stub.c"),
                    "-o",
                    str(root / "libstub.so"),
                ],
                check=True,
                capture_output=True,
            )
            subprocess.run(
                [
                    *common,
                    "-rdynamic",
                    str(here / "allocation_fixture.c"),
                    "-L" + str(root),
                    "-lstub",
                    "-Wl,-rpath," + str(root),
                    "-o",
                    str(root / "fixture"),
                ],
                check=True,
                capture_output=True,
            )
            for detail in (False, True):
                with self.subTest(detail=detail):
                    subprocess.run(
                        [
                            *common,
                            "-shared",
                            "-fPIC",
                            *(["-DMAINSTREAM_PERF_ALLOCATION_STACKS=1"] if detail else []),
                            str(shared / "resource_observer.c"),
                            "-ldl",
                            "-pthread",
                            "-o",
                            str(root / "observer.so"),
                        ],
                        check=True,
                        capture_output=True,
                    )
                    output = root / "resources.jsonl"
                    result = subprocess.run(
                        [str(root / "fixture")],
                        check=True,
                        capture_output=True,
                        text=True,
                        timeout=10,
                        env=os.environ
                        | {
                            "LD_PRELOAD": str(root / "observer.so"),
                            "MAINSTREAM_PERF_RESOURCES": str(output),
                        },
                    )
                    rows = [json.loads(line) for line in output.read_text().splitlines()]
                    held = next(row for row in rows if row["counts"]["hip_device"]["live"] == 3)
                    for row in rows:
                        self.assertEqual(row["overflows"], 0)
                        self.assertEqual(row["untracked_releases"], 0)
                        self.assertEqual(row["resolution_failures"], 0)
                        if detail:
                            self.assertTrue(row["process_maps_complete"])
                            self.assertTrue(row["process_maps"])
                            allocations = row["device_allocations"]
                            self.assertEqual(len(allocations), row["counts"]["hip_device"]["live"])
                            self.assertEqual(
                                sum(a["bytes"] for a in allocations),
                                row["counts"]["hip_device"]["units"],
                            )
                        else:
                            self.assertNotIn("device_allocations", row)
                            self.assertNotIn("process_maps", row)
                    self.assertEqual(rows[-1]["counts"]["hip_device"]["live"], 0)
                    if detail:
                        frames = [a for a in held["device_allocations"] if a["bytes"] == 3110400]
                        self.assertEqual(len(frames), 2)
                        caller = int(result.stdout.strip(), 16)
                        for frame in frames:
                            self.assertTrue(
                                any(caller <= int(pc, 16) < caller + 256 for pc in frame["stack"]),
                                frame,
                            )
                        self.assertEqual(rows[-1]["device_allocations"], [])


if __name__ == "__main__":
    unittest.main()
