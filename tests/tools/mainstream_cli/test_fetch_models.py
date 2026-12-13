#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import os
import stat
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
SCRIPT = REPO / "scripts" / "fetch-models.sh"
YOLO_SHA = "634279b40c07c6391472c51ad45b81ebc48706a9a1fe72dd3396322acd0c053b"


class FocusedFetchContractTest(unittest.TestCase):
    def test_only_yolo_and_dest_only_download_one_verified_file(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bin_dir = root / "bin"
            bin_dir.mkdir()
            log = root / "calls.log"
            curl = bin_dir / "curl"
            curl.write_text(
                "#!/usr/bin/env python3\n"
                "import pathlib, sys\n"
                f"pathlib.Path({str(log)!r}).open('a').write(' '.join(sys.argv[1:]) + '\\n')\n"
                "out = pathlib.Path(sys.argv[sys.argv.index('-o') + 1])\n"
                "out.write_bytes(b'x' * 2048)\n"
            )
            sha = bin_dir / "sha256sum"
            sha.write_text(f"#!/bin/sh\necho '{YOLO_SHA}  ' \"$1\"\n")
            for executable in (curl, sha):
                executable.chmod(executable.stat().st_mode | stat.S_IXUSR)
            dest = root / "project models"
            # Run a copy in an empty checkout: a real checkout may already hold
            # tests/models/yolo11n.onnx (GPU host), which the script reuses.
            checkout_scripts = root / "checkout" / "scripts"
            checkout_scripts.mkdir(parents=True)
            script = checkout_scripts / SCRIPT.name
            script.write_bytes(SCRIPT.read_bytes())
            script.chmod(script.stat().st_mode | stat.S_IXUSR)
            env = os.environ.copy()
            env["PATH"] = f"{bin_dir}:{env['PATH']}"
            result = subprocess.run(
                [
                    str(script),
                    "--only",
                    "yolo11n",
                    "--dest",
                    str(dest),
                    "--dest-only",
                ],
                env=env,
                capture_output=True,
                text=True,
                timeout=30,
                check=False,
            )
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            self.assertEqual((dest / "yolo11n.onnx").read_bytes(), b"x" * 2048)
            calls = log.read_text()
            self.assertEqual(calls.count("\n"), 1, calls)
            self.assertIn("yolo11n.onnx", calls)
            self.assertNotIn("resnet", calls)
            self.assertNotIn("openvino", calls.lower())

    def test_dest_only_requires_destination_and_rejects_unknown_model(self) -> None:
        # $MAINSTREAM_MODELS_DIR stands in for --dest, so it must not leak in.
        env = {k: v for k, v in os.environ.items() if k != "MAINSTREAM_MODELS_DIR"}
        for args in (("--dest-only",), ("--only", "unknown")):
            result = subprocess.run(
                [str(SCRIPT), *args],
                capture_output=True,
                text=True,
                timeout=10,
                check=False,
                env=env,
            )
            self.assertEqual(result.returncode, 2)


if __name__ == "__main__":
    unittest.main()
