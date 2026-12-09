# SPDX-License-Identifier: Apache-2.0
import json
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class ObserverReuseTests(unittest.TestCase):
    def test_completed_backend_release_allows_reuse_before_wrapper_returns(self):
        if not shutil.which("cc"):
            self.skipTest("native C compiler required")
        h = Path(__file__).parent.resolve()
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            common = ["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror"]
            observer, stub, binary = root / "observer.so", root / "libreuse.so", root / "reuse"
            subprocess.run(
                [
                    *common,
                    "-shared",
                    "-fPIC",
                    str(h / "resource_observer.c"),
                    "-ldl",
                    "-pthread",
                    "-o",
                    str(observer),
                ],
                check=True,
                capture_output=True,
            )
            fixture = str(h / "fixtures/observer_reuse_race.c")
            subprocess.run(
                [
                    *common,
                    "-shared",
                    "-fPIC",
                    "-DOBSERVER_REUSE_STUB",
                    fixture,
                    "-pthread",
                    "-o",
                    str(stub),
                ],
                check=True,
                capture_output=True,
            )
            subprocess.run(
                [
                    *common,
                    fixture,
                    "-L" + str(root),
                    "-lreuse",
                    "-Wl,-rpath," + str(root),
                    "-pthread",
                    "-o",
                    str(binary),
                ],
                check=True,
                capture_output=True,
            )
            for mode in ("hip", "async", "va", "surfaces", "failure", "unknown"):
                with self.subTest(mode=mode):
                    subprocess.run([str(binary), mode], check=True, capture_output=True, timeout=10)
                    output = root / (mode + ".jsonl")
                    result = subprocess.run(
                        [str(binary), mode],
                        env=os.environ
                        | {"LD_PRELOAD": str(observer), "MAINSTREAM_PERF_RESOURCES": str(output)},
                        text=True,
                        capture_output=True,
                        timeout=10,
                    )
                    self.assertEqual(result.returncode, 0, result.stderr)
                    rows = [json.loads(line) for line in output.read_text().splitlines()]
                    final = rows[-1]
                    self.assertEqual(final["overflows"], 0)
                    self.assertEqual(final["untracked_releases"], 1 if mode == "unknown" else 0)
                    self.assertEqual(
                        sum(final["untracked_release_groups"].values()), final["untracked_releases"]
                    )
                    kind = (
                        "va_buffers"
                        if mode == "va"
                        else "va_surfaces"
                        if mode == "surfaces"
                        else "hip_device"
                    )
                    expected = (
                        0
                        if mode == "unknown"
                        else 1
                        if mode == "failure"
                        else 4
                        if mode == "surfaces"
                        else 2
                    )
                    count = final["counts"][kind]
                    self.assertEqual(count["created"], expected)
                    self.assertEqual(count["released"], expected)
                    self.assertEqual(count["live"], 0)
                    self.assertEqual(count["units"], 0)
                    if mode not in ("failure", "unknown"):
                        live = 2 if mode == "surfaces" else 1
                        units = 2 if mode == "surfaces" else 29
                        self.assertTrue(
                            any(
                                row["counts"][kind]["live"] == live
                                and row["counts"][kind]["units"] == units
                                for row in rows
                            )
                        )


if __name__ == "__main__":
    unittest.main()
