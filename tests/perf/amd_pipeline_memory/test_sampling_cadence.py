# SPDX-License-Identifier: Apache-2.0
import os
import subprocess
import tempfile
import unittest
from pathlib import Path


class SamplingCadenceTests(unittest.TestCase):
    def test_write_cost_and_spurious_wakes_do_not_move_sampling_deadlines(self):
        here = Path(__file__).parent
        with tempfile.TemporaryDirectory() as temporary:
            binary = Path(temporary) / "cadence"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    str(here / "sampling_cadence_fixture.c"),
                    "-ldl",
                    "-pthread",
                    "-o",
                    str(binary),
                ],
                check=True,
                capture_output=True,
            )
            env = os.environ.copy()
            env.pop("MAINSTREAM_PERF_RESOURCES", None)
            for mode in ("normal", "spurious", "overrun"):
                with self.subTest(mode=mode):
                    subprocess.run(
                        [str(binary), mode], check=True, capture_output=True, timeout=10, env=env
                    )


if __name__ == "__main__":
    unittest.main()
