# SPDX-License-Identifier: Apache-2.0
import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class TrackerProfileTests(unittest.TestCase):
    def test_public_callback_status_outputs_and_mask_storage_are_preserved(self):
        if (
            not shutil.which("c++")
            or not shutil.which("pkg-config")
            or subprocess.run(["pkg-config", "--exists", "glib-2.0"], check=False).returncode
        ):
            self.skipTest("C++ compiler and GLib headers required")
        harness = Path(__file__).parent.resolve()
        flags = shlex.split(
            subprocess.check_output(["pkg-config", "--cflags", "glib-2.0"], text=True)
        )
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "tracker-observer"
            subprocess.run(
                [
                    "c++",
                    "-std=c++17",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    f"-I{harness.parents[2] / 'includes'}",
                    str(harness / "fixtures/tracker_profile_test.cpp"),
                    *flags,
                    "-o",
                    str(binary),
                ],
                check=True,
                capture_output=True,
            )
            subprocess.run([str(binary)], env=os.environ.copy(), check=True, capture_output=True)


if __name__ == "__main__":
    unittest.main()
