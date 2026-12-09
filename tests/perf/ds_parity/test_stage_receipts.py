# SPDX-License-Identifier: Apache-2.0
import copy
import json
import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

from stage_receipts import validate_receipts

STAGES = ("source", "decode", "convert", "mux", "infer", "sink")


def result():
    stages = {}
    for name in STAGES:
        histogram = [0] * 16
        if name in STAGES[:3]:
            histogram[0] = 6
        else:
            histogram[:3] = [1, 1, 1]
        stages[name] = dict(
            buffers=6 if name in STAGES[:3] else 3,
            frames=6,
            per_source=[2, 2, 2],
            batch_histogram=histogram,
        )
    return dict(
        status="complete",
        eos=True,
        errors=0,
        sources=3,
        capacity=2,
        expected_provider_calls=4,
        objects=12,
        payloads=6,
        stages=stages,
    )


def raw(value):
    return (
        "STAGE_RECEIPTS "
        + json.dumps(value)
        + "\nmainstream-nvinfer-primary: batch=2 calls=4 samples=6 failures=0 preproc-us=10\n"
    )


class StageReceiptTests(unittest.TestCase):
    def test_full_eos_counts_partial_batches_and_provider_calls_must_reconcile(self):
        good = result()
        self.assertTrue(validate_receipts(raw(good), 3, 2, 2, "amd")["valid"])
        for stage in STAGES:
            bad = copy.deepcopy(good)
            bad["stages"][stage]["per_source"][2] -= 1
            self.assertFalse(validate_receipts(raw(bad), 3, 2, 2, "amd")["valid"])
        for field, value in (
            ("eos", False),
            ("errors", 1),
            ("errors", False),
            ("expected_provider_calls", 3),
            ("objects", 0),
            ("payloads", 0),
        ):
            self.assertFalse(validate_receipts(raw(good | {field: value}), 3, 2, 2, "amd")["valid"])
        bad = copy.deepcopy(good)
        bad["stages"]["mux"]["batch_histogram"] = [0] * 16
        self.assertFalse(validate_receipts(raw(bad), 3, 2, 2, "amd")["valid"])
        for text in (
            raw(good).replace("calls=4", "calls=3"),
            raw(good).replace("samples=6", "samples=5"),
            raw(good).replace("failures=0", "failures=1"),
            "STAGE_RECEIPTS " + json.dumps(good),
            raw(good) + raw(good),
        ):
            self.assertFalse(validate_receipts(text, 3, 2, 2, "amd")["valid"])
        self.assertTrue(
            validate_receipts("STAGE_RECEIPTS " + json.dumps(good), 3, 2, 2, "nvidia")["valid"]
        )
        for value in (None, [], "invalid"):
            bad = copy.deepcopy(good)
            bad["stages"]["infer"] = value
            self.assertFalse(validate_receipts(raw(bad), 3, 2, 2, "amd")["valid"])

    def test_borrowed_metadata_counts_reordered_partial_batches_without_changing_refs(self):
        if (
            not shutil.which("cc")
            or not shutil.which("pkg-config")
            # The metadata header includes gst/video/video.h from gst-plugins-base.
            or subprocess.run(
                ["pkg-config", "--exists", "gstreamer-video-1.0"], check=False
            ).returncode
        ):
            self.skipTest("GStreamer and gst-plugins-base development headers required")
        harness = Path(__file__).parent.resolve()
        includes = harness.parents[2] / "includes"
        flags = shlex.split(
            subprocess.check_output(
                ["pkg-config", "--cflags", "--libs", "gstreamer-video-1.0"], text=True
            )
        )
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "receipts"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    f"-I{includes}",
                    str(harness / "fixtures/stage_receipts_test.c"),
                    *flags,
                    "-lm",
                    "-o",
                    str(binary),
                ],
                check=True,
                capture_output=True,
            )
            env = os.environ | {
                name: ""
                for name in (
                    "GST_PLUGIN_PATH",
                    "GST_PLUGIN_SYSTEM_PATH",
                    "GST_PLUGIN_PATH_1_0",
                    "GST_PLUGIN_SYSTEM_PATH_1_0",
                )
            }
            for mode in ("valid", "bad-count", "bad-source"):
                observed = subprocess.run(
                    [str(binary), mode], env=env, text=True, capture_output=True, check=True
                )
                self.assertEqual(
                    validate_receipts(observed.stdout, 3, 2, 2, "amd")["valid"],
                    mode == "valid",
                    observed.stdout,
                )


if __name__ == "__main__":
    unittest.main()
