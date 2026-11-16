#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
LAUNCHER = REPO / "mainstream"


class BenchmarkCommandContractTest(unittest.TestCase):
    def test_cli_executes_app_and_writes_measured_report_without_config_changes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            runtime = root / "runtime"
            app = runtime / "build" / "apps" / "mainstream-app" / "deepstream-app"
            app.parent.mkdir(parents=True)
            (runtime / "build" / "gst-plugins").mkdir(parents=True)
            app.write_text(
                "#!/usr/bin/env python3\n"
                "import time\n"
                "print('**PERF:  FPS 0 (Avg)', flush=True)\n"
                "print('**PERF:  0.00 (0.00)', flush=True)\n"
                "time.sleep(2)\n"
                "print('**PERF:  10.00 (10.00)', flush=True)\n"
                "print('**PERF:  20.00 (15.00)', flush=True)\n"
                "print('App run successful', flush=True)\n"
            )
            app.chmod(0o755)
            project = root / "project"
            project.mkdir()
            config = project / "pipeline.txt"
            original = (
                "[source0]\nenable=1\ntype=2\nuri=file:///tmp/demo.mp4\n[sink0]\nenable=1\ntype=2\n"
            )
            config.write_text(original)
            (project / "mainstream.toml").write_text(
                '[project]\nname="fixture"\ntemplate="external"\nconfig="pipeline.txt"\n'
            )
            output = root / "result.json"
            env = os.environ.copy()
            env["HOME"] = str(root)
            result = subprocess.run(
                [
                    str(LAUNCHER),
                    "--json",
                    "--runtime",
                    str(runtime),
                    "benchmark",
                    str(project),
                    "--ds-version",
                    "9.1",
                    "--duration",
                    "1",
                    "--warmup",
                    "0",
                    "--output",
                    str(output),
                ],
                capture_output=True,
                text=True,
                timeout=30,
                check=False,
                env=env,
            )
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            report = json.loads(output.read_text())
            self.assertEqual(report["schema"], "mainstream.benchmark.v1")
            self.assertEqual(report["aggregate_fps"], 15.0)
            self.assertEqual(report["run_results"][0]["sample_count"], 2)
            self.assertEqual(config.read_text(), original)
            self.assertFalse(list(project.glob(".mainstream-benchmark-*")))
            self.assertEqual(json.loads(result.stdout)["aggregate_fps"], 15.0)


if __name__ == "__main__":
    unittest.main()
