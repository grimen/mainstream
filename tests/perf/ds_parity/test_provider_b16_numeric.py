# SPDX-License-Identifier: Apache-2.0
import json
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class B16NumericalTests(unittest.TestCase):
    def test_batch_sixteen_matches_independent_samples_and_rejects_bad_values(self):
        if not shutil.which("cc"):
            self.skipTest("native compiler required")
        harness = Path(__file__).parent.resolve()
        providers = harness.parents[2] / "src/libs/infer/providers"
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "numeric"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    f"-I{providers}",
                    f"-I{harness / 'fixtures'}",
                    str(harness / "provider_b16_numeric.c"),
                    str(harness / "fixtures/provider_bench_stub.c"),
                    "-lm",
                    "-o",
                    str(binary),
                ],
                check=True,
                capture_output=True,
            )
            env = os.environ | {"MAINSTREAM_MIGRAPHX_GRAPH": "1"}
            result = subprocess.run(
                [str(binary), "model", "cache"], env=env, text=True, capture_output=True, timeout=30
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            prefix = "B16_NUMERICAL_RESULT "
            report = json.loads(
                next(
                    line[len(prefix) :]
                    for line in result.stdout.splitlines()
                    if line.startswith(prefix)
                )
            )
            self.assertEqual(report["samples"], 16)
            self.assertEqual(report["reference_batch"], 1)
            self.assertEqual(report["batch"], 16)
            self.assertEqual(report["output_shape"], [16, 3, 640, 640])
            self.assertGreater(report["compared_values"], 0)
            self.assertEqual(report["mismatched_values"], 0)
            self.assertEqual(report["nonfinite_values"], 0)
            for variable in (
                "STUB_CORRUPT_SAMPLE",
                "STUB_NONFINITE_SAMPLE",
                "STUB_WRONG_OUTPUT_BATCH",
            ):
                with self.subTest(failure=variable):
                    result = subprocess.run(
                        [str(binary), "model", "cache"],
                        env=env | {variable: "1"},
                        text=True,
                        capture_output=True,
                        timeout=30,
                    )
                    self.assertNotEqual(result.returncode, 0)
                    self.assertNotIn('"status":"complete"', result.stdout)


if __name__ == "__main__":
    unittest.main()
