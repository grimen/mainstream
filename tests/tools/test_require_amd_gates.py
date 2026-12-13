#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""MAINSTREAM_REQUIRE_AMD=1 turns per-suite AMD opt-ins into failures, not skips.

Contract (tests/libs/surface, obj_encode, servicemaker_action_3d): on the AMD
gate a missing prerequisite FAILS. These launchers had a second opt-in variable
(MAINSTREAM_RUN_AMD_PYTHON_APPS, TRITON_ENSEMBLE_ENABLE_GPU,
UNIXFD_DMABUF_ENABLE_HARDWARE) and printed SKIP on the AMD gate when only
MAINSTREAM_REQUIRE_AMD was set. Each case below withholds a prerequisite:
with MAINSTREAM_REQUIRE_AMD=1 the launcher must exit non-zero without a SKIP
line; without it the CPU behaviour (SKIP) stays.
"""

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OPT_INS = (
    "MAINSTREAM_REQUIRE_AMD",
    "MAINSTREAM_RUN_AMD_PYTHON_APPS",
    "DEEPSTREAM_PYTHON_APPS",
    "DEEPSTREAM_PYTHON_APPS_SSD",
    "TRITON_ENSEMBLE_ENABLE_GPU",
    "UNIXFD_DMABUF_ENABLE_HARDWARE",
)


def run(argv, require_amd, extra=None):
    env = {k: v for k, v in os.environ.items() if k not in OPT_INS}
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    if require_amd:
        env["MAINSTREAM_REQUIRE_AMD"] = "1"
    env.update(extra or {})
    done = subprocess.run(
        [sys.executable, *argv],
        cwd=ROOT,
        env=env,
        capture_output=True,
        text=True,
        timeout=120,
        check=False,
    )
    return done.returncode, done.stdout + done.stderr


def skipped(output):
    return any(line.startswith("SKIP") for line in output.splitlines())


class RequireAmdFailsClosed(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="require-amd-gates-")
        # No gst-plugins/ here: every runner must stop on a missing prerequisite.
        self.build = Path(self.tmp.name) / "no-build"
        self.gst = {
            "GST_PLUGIN_PATH": self.tmp.name,
            "GST_PLUGIN_SYSTEM_PATH_1_0": self.tmp.name,
            "GST_REGISTRY": str(Path(self.tmp.name) / "registry.bin"),
        }

    def tearDown(self):
        self.tmp.cleanup()

    def check(self, argv, extra=None, cpu_skip_codes=(0,)):
        rc, output = run(argv, require_amd=True, extra=extra)
        self.assertFalse(skipped(output), f"SKIP under MAINSTREAM_REQUIRE_AMD=1:\n{output}")
        self.assertNotIn(rc, (0, 77), f"rc {rc} under MAINSTREAM_REQUIRE_AMD=1:\n{output}")
        rc, output = run(argv, require_amd=False, extra=extra)
        self.assertTrue(skipped(output), f"CPU run no longer skips:\n{output}")
        self.assertIn(rc, cpu_skip_codes, output)

    def test_upstream_python_samples(self):
        self.check(
            [
                "tests/bindings/run_pyds_upstream_samples.py",
                "--sample",
                "1",
                "--build",
                str(self.build),
            ]
        )

    def test_extended_python_samples(self):
        self.check(
            [
                "tests/bindings/run_pyds_extended_samples.py",
                "--app",
                "deepstream-segmentation",
                "--build",
                str(self.build),
            ]
        )

    def test_triton_ensemble_acceptance(self):
        self.check(["tests/apps/triton_ensemble/run_acceptance.py"], cpu_skip_codes=(77,))

    def test_unixfd_dmabuf(self):
        self.check(["tests/libs/gstelements/unixfd/test_nvunixfd_dmabuf.py"], extra=self.gst)


# Makes importlib find no "torch" module, whatever the interpreter has installed.
NO_TORCH = """
import sys

# importlib.util.find_spec returns None for a None entry in sys.modules.
sys.modules["torch"] = None
"""


class ProfileNotInstalledSkips(unittest.TestCase):
    """The optional profiles of scripts/gpu-host-test-env.sh (--with-torch,
    --with-savant) are not part of the base GPU-host install. Their tests skip,
    with and without MAINSTREAM_REQUIRE_AMD=1, and the SKIP line names the
    profile so the run report says what to install."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="profile-skips-")
        Path(self.tmp.name, "sitecustomize.py").write_text(NO_TORCH)

    def tearDown(self):
        self.tmp.cleanup()

    def check(self, argv, profile, extra=None):
        for require_amd in (False, True):
            rc, output = run(argv, require_amd=require_amd, extra=extra)
            lines = [line for line in output.splitlines() if line.startswith("SKIP")]
            self.assertTrue(lines, f"no SKIP (require_amd={require_amd}):\n{output}")
            self.assertIn(profile, lines[0], output)
            self.assertIn("not installed", lines[0], output)
            self.assertEqual(rc, 0, output)

    def test_torch_samples_name_the_torch_profile(self):
        no_torch = {"PYTHONPATH": self.tmp.name}
        for variant in ("pipeline1", "flow_appsrc", "pipeline_appsrc"):
            with self.subTest(variant=variant):
                self.check(
                    ["tests/apps/pyservicemaker_samples/run_sample.py", variant],
                    "--with-torch",
                    extra=no_torch,
                )

    def test_savant_parity_names_the_savant_profile(self):
        for script in ("test_two_run.py", "test_tracker_two_run.py"):
            with self.subTest(script=script):
                self.check(
                    [f"tests/savant_parity/{script}"],
                    "--with-savant",
                    extra={"SAVANT_PARITY": ""},
                )


if __name__ == "__main__":
    unittest.main()
