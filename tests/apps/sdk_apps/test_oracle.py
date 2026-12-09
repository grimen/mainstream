#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import subprocess
import sys
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import run_acceptance

CATALOG = {
    "applications": [
        {
            "id": "unit_app",
            "name": "unit-app",
            "tests": ["unit_app_acceptance"],
            "evidence": "real detector output",
            "output_pattern": "Number of objects = [1-9][0-9]*",
        }
    ]
}


class AcceptanceOracleTest(unittest.TestCase):
    def invoke(self, output, returncode=0):
        argv = ["run_acceptance.py", "--app-id", "unit_app", "--build", "/tmp/build"]
        completed = subprocess.CompletedProcess(["ctest"], returncode, output, "")
        with (
            mock.patch.object(sys, "argv", argv),
            mock.patch.object(run_acceptance.json, "loads", return_value=CATALOG),
            mock.patch.object(run_acceptance.subprocess, "run", return_value=completed) as run,
        ):
            with mock.patch("builtins.print"):
                run_acceptance.main()
        expression = run.call_args.args[0][-1]
        self.assertEqual(expression, "^(unit_app_acceptance)$")

    def test_requires_application_output(self):
        with self.assertRaisesRegex(RuntimeError, "missing functional output"):
            self.invoke("Test  #1: unit_app_acceptance .....   Passed\n")

    def test_rejects_skip(self):
        with self.assertRaisesRegex(RuntimeError, "SKIP is not PASS"):
            self.invoke("SKIP: no model\nTest  #1: unit_app_acceptance .....   Passed\n")

    def test_accepts_detection_output(self):
        output = (
            "Test  #1: unit_app_acceptance .....   Passed\nFrame Number = 3 Number of objects = 2\n"
        )
        self.invoke(output)


if __name__ == "__main__":
    unittest.main()
