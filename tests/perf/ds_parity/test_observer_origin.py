# SPDX-License-Identifier: Apache-2.0
import json
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class OriginObserverTests(unittest.TestCase):
    def observe(self, gst):
        if not shutil.which("cc"):
            self.skipTest("native compiler required")
        flags = []
        if gst:
            probe = subprocess.run(
                ["pkg-config", "--cflags", "--libs", "gstreamer-1.0"],
                capture_output=True,
                text=True,
                check=False,
            )
            if probe.returncode:
                self.skipTest("GStreamer development headers required")
            flags = probe.stdout.split()
        harness = Path(__file__).parent
        fixture = harness / "fixtures/observer_origin.c"
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            common = ["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror"]
            defines = ["-DORIGIN_GST=1"] if gst else []
            modules = [root / "gstnvmultistream.so", root / "other-module.so"]
            for marker, module in enumerate(modules, 3):
                subprocess.run(
                    [
                        *common,
                        "-shared",
                        "-fPIC",
                        "-DORIGIN_MODULE=1",
                        f"-DORIGIN_MARKER={marker}",
                        *defines,
                        str(fixture),
                        *flags,
                        "-ldl",
                        "-o",
                        str(module),
                    ],
                    capture_output=True,
                    check=True,
                )
            binary = root / "process"
            subprocess.run(
                [*common, *defines, str(fixture), *flags, "-ldl", "-o", str(binary)],
                capture_output=True,
                check=True,
            )
            environment = os.environ | {
                "GST_PLUGIN_PATH": "",
                "GST_PLUGIN_SYSTEM_PATH": "",
                "GST_PLUGIN_PATH_1_0": "",
                "GST_PLUGIN_SYSTEM_PATH_1_0": "",
            }
            subprocess.run(
                [str(binary), *map(str, modules)],
                env=environment,
                capture_output=True,
                check=True,
                timeout=10,
            )
            observer = root / "observer.so"
            subprocess.run(
                [
                    *common,
                    "-shared",
                    "-fPIC",
                    "-DMAINSTREAM_PERF_NO_SURFACE=1",
                    "-DMAINSTREAM_PERF_SURFACE_CREATE=1",
                    *(["-DMAINSTREAM_PERF_GST_POOL=1"] if gst else []),
                    str(harness / "resource_observer.c"),
                    *flags,
                    "-ldl",
                    "-pthread",
                    "-o",
                    str(observer),
                ],
                capture_output=True,
                check=True,
            )
            symbols = subprocess.check_output(
                ["nm", "-D", "--defined-only", str(observer)], text=True
            )
            self.assertNotIn(
                " NvBufSurfaceDestroy\n",
                symbols,
                "creation-only observation must not intercept opaque releases",
            )
            output = root / "resources.jsonl"
            result = subprocess.run(
                [str(binary), *map(str, modules)],
                env=environment
                | {"LD_PRELOAD": str(observer), "MAINSTREAM_PERF_RESOURCES": str(output)},
                capture_output=True,
                text=True,
                timeout=10,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            final = json.loads(output.read_text().splitlines()[-1])
            self.assertTrue(final.get("surface_creation_observation"))
            self.assertIs(final["surface_observation"], False)
            self.assertEqual(
                final["surface_creations"],
                {
                    "success": 4,
                    "slots": 14,
                    "mux_success": 2,
                    "mux_slots": 5,
                    "other_success": 2,
                    "other_slots": 9,
                    "unknown_success": 0,
                    "unknown_slots": 0,
                    "null_outputs": 0,
                },
            )
            self.assertEqual(final["counts"]["surfaces"]["created"], 0)
            self.assertEqual(final["counts"]["surfaces"]["released"], 0)
            self.assertEqual(final["resolution_failures"], 0)
            self.assertEqual(final["untracked_releases"], 0)
            if gst:
                expected = {
                    "calls": 4,
                    "success": 2,
                    "empty_misses": 1,
                    "dontwait": 4,
                    "flushing": 1,
                    "other": 0,
                }
                self.assertEqual({key: final["gst_pool_mux"][key] for key in expected}, expected)
                other = {
                    "calls": 2,
                    "success": 1,
                    "empty_misses": 1,
                    "dontwait": 2,
                    "flushing": 0,
                    "other": 0,
                }
                self.assertEqual({key: final["gst_pool_other"][key] for key in other}, other)
                self.assertEqual(final["gst_pool_unknown"]["calls"], 0)
                self.assertEqual(final["gst_pool"]["calls"], 6)
            return final

    def test_creation_only_observer_preserves_two_local_origins_and_release_callbacks(self):
        self.observe(False)

    def test_pool_outcomes_are_attributed_to_mux_without_changing_returns(self):
        self.observe(True)


if __name__ == "__main__":
    unittest.main()
