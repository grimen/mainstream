# SPDX-License-Identifier: Apache-2.0
import json
import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class BufferStatsTests(unittest.TestCase):
    def run_fixture(self, observe_pool=False, helper=False):
        if (
            not shutil.which("cc")
            or not shutil.which("pkg-config")
            or subprocess.run(["pkg-config", "--exists", "gstreamer-1.0"], check=False).returncode
        ):
            self.skipTest("GStreamer development packages are required")
        flags = shlex.split(
            subprocess.check_output(
                ["pkg-config", "--cflags", "--libs", "gstreamer-1.0"], text=True
            )
        )
        fixture = Path(__file__).parent / "fixtures/buffer_stats_test.c"
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "buffer_stats_test"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    str(fixture),
                    *flags,
                    "-o",
                    str(binary),
                ],
                check=True,
                capture_output=True,
            )
            observer_env = {}
            if observe_pool:
                library = Path(directory) / "observer.so"
                subprocess.run(
                    [
                        "cc",
                        "-std=c11",
                        "-O2",
                        "-Wall",
                        "-Wextra",
                        "-Werror",
                        "-shared",
                        "-fPIC",
                        "-DMAINSTREAM_PERF_GST_POOL=1",
                        "-DMAINSTREAM_PERF_NO_SURFACE=1",
                        str(fixture.parent.parent / "resource_observer.c"),
                        *flags,
                        "-ldl",
                        "-pthread",
                        "-o",
                        str(library),
                    ],
                    check=True,
                    capture_output=True,
                )
                observer_env = {
                    "LD_PRELOAD": str(library),
                    "MAINSTREAM_PERF_RESOURCES": str(Path(directory) / "resources.%p.jsonl"),
                }
            result = subprocess.run(
                [str(binary)],
                # The observer writes one file per process. Scan no plugin directory
                # and keep the registry scan in-process, so GStreamer's forked
                # plugin scanner does not add a file of its own.
                env=os.environ
                | {
                    "GST_PLUGIN_PATH": "",
                    "GST_PLUGIN_SYSTEM_PATH": "",
                    "GST_PLUGIN_PATH_1_0": "",
                    "GST_PLUGIN_SYSTEM_PATH_1_0": "",
                    "GST_REGISTRY_FORK": "no",
                    "GST_REGISTRY": str(Path(directory) / "registry.bin"),
                }
                | observer_env,
                text=True,
                capture_output=True,
                timeout=30,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("pool reuse and concurrent stage observations pass", result.stdout)
            if observe_pool:
                if helper:
                    subprocess.run(["/usr/bin/true"], env=os.environ | observer_env, check=True)
                paths = sorted(Path(directory).glob("resources.*.jsonl"))
                self.assertEqual(len(paths), 2 if helper else 1)
                finals = []
                for path in paths:
                    rows = [json.loads(line) for line in path.read_text().splitlines()]
                    self.assertTrue(rows[-1]["final"])
                    self.assertTrue(
                        all(str(row["pid"]) == path.stem.split(".")[-1] for row in rows)
                    )
                    finals.append(rows[-1])
                if helper:
                    self.assertEqual(sorted(row["gst_pool"]["calls"] for row in finals), [0, 301])
                return next(row for row in finals if row["gst_pool"]["calls"] == 301)

    def test_observation_preserves_refs_pool_reuse_and_concurrent_lifetimes(self):
        self.run_fixture()

    def test_pool_observer_preserves_exhaustion_and_inactive_returns(self):
        final = self.run_fixture(observe_pool=True)
        self.assertTrue(final.get("gst_pool_observation"))
        self.assertEqual(final["gst_pool"]["calls"], 301)
        self.assertEqual(final["gst_pool"]["success"], 200)
        self.assertEqual(final["gst_pool"]["empty_misses"], 100)
        self.assertEqual(final["gst_pool"]["dontwait"], 100)
        self.assertEqual(final["gst_pool"]["flushing"], 1)
        self.assertEqual(final["gst_pool"]["other"], 0)
        self.assertGreater(final["gst_pool"]["elapsed_ns"], 0)

    def test_process_scoped_output_keeps_exec_helper_evidence_separate(self):
        self.run_fixture(observe_pool=True, helper=True)


if __name__ == "__main__":
    unittest.main()
