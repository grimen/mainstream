# SPDX-License-Identifier: Apache-2.0
import json
import os
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class OutputProfileTests(unittest.TestCase):
    def test_parser_outputs_reach_metadata_and_failed_or_corrupt_outputs_cannot_complete(self):
        if (
            not shutil.which("cc")
            or not shutil.which("c++")
            or not shutil.which("pkg-config")
            or subprocess.run(
                ["pkg-config", "--exists", "gstreamer-video-1.0"], check=False
            ).returncode
        ):
            self.skipTest("C/C++ compilers and GStreamer development libraries required")
        harness = Path(__file__).parent.resolve()
        repo = harness.parents[2]
        engine = repo / "src/libs/gstelements/nvinfer"
        flags = shlex.split(
            subprocess.check_output(
                ["pkg-config", "--cflags", "--libs", "gstreamer-video-1.0"], text=True
            )
        )
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            includes = [
                f"-I{repo / 'includes'}",
                f"-I{engine}",
                f"-I{repo / 'src/libs/infer/providers'}",
                f"-I{repo / 'src/libs/infer/providers/migraphx'}",
                f"-I{repo / 'src/libs/roi_gather'}",
                # nvinfer_custom_parser.cpp includes the YOLO GPU decode ABI
                # header, as src/libs/gstelements/nvinfer/CMakeLists.txt does.
                f"-I{repo / 'tools/yolo_deepstream/deepstream_yolo/nvdsinfer_custom_impl_Yolo'}",
            ]
            common = [
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-ffunction-sections",
                "-fdata-sections",
                *includes,
                *flags,
            ]
            objects = []
            for name in (
                "src/libs/gstelements/nvinfer/nvinfer_cfg.c",
                "src/libs/gstelements/nvinfer/nvinfer_cluster.c",
                "src/libs/inferutils/nvdsinfer_dbscan.c",
                "src/libs/nvds_meta/nvds_meta.c",
            ):
                obj = root / (Path(name).stem + ".o")
                subprocess.run(
                    ["cc", *common, "-c", str(repo / name), "-o", str(obj)],
                    check=True,
                    capture_output=True,
                )
                objects.append(str(obj))
            obj = root / "custom-parser.o"
            subprocess.run(
                [
                    "c++",
                    "-std=c++17",
                    *common,
                    "-Wno-missing-field-initializers",
                    "-Wno-non-c-typedef-for-linkage",
                    "-c",
                    str(engine / "nvinfer_custom_parser.cpp"),
                    "-o",
                    str(obj),
                ],
                check=True,
                capture_output=True,
            )
            objects.append(str(obj))
            obj = root / "bench.o"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    *common,
                    "-Wno-error=unused-variable",
                    "-Wno-error=unused-function",
                    f'-DMAINSTREAM_ENGINE_SOURCE="{engine / "nvinfer_engine.c"}"',
                    "-c",
                    str(harness / "output_component_bench.c"),
                    "-o",
                    str(obj),
                ],
                check=True,
                capture_output=True,
            )
            binary = root / "output-profile"
            subprocess.run(
                [
                    "c++",
                    str(obj),
                    *objects,
                    *flags,
                    "-Wl,--gc-sections",
                    "-ldl",
                    "-lm",
                    "-pthread",
                    "-o",
                    str(binary),
                ],
                check=True,
                capture_output=True,
            )
            parser = root / "parser.so"
            subprocess.run(
                [
                    "c++",
                    "-std=c++17",
                    "-shared",
                    "-fPIC",
                    *includes,
                    str(harness / "fixtures/output_profile_parser.cpp"),
                    "-o",
                    str(parser),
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
            command = [str(binary), str(parser), "ProfileFixture", "3", "host", "observed"]
            result = subprocess.run(command, env=env, text=True, capture_output=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)
            report = json.loads(
                next(
                    line.split(" ", 1)[1]
                    for line in result.stdout.splitlines()
                    if line.startswith("OUTPUT_PROFILE ")
                )
            )
            self.assertEqual(report["status"], "complete")
            self.assertEqual(report["samples"], 3)
            self.assertEqual(report["detections"], 60)
            self.assertEqual(report["parser_calls"], 3)
            self.assertFalse(report["device_staging"])
            self.assertEqual(report["staging_bytes"], 0)
            self.assertEqual(
                report["total_ns"],
                sum(
                    report[key]
                    for key in ("staging_ns", "custom_parse_ns", "attachment_ns", "other_ns")
                ),
            )
            unsupported = subprocess.run(
                [str(binary), str(parser), "ProfileFixture", "3", "device", "observed"],
                env=env,
                text=True,
                capture_output=True,
                timeout=30,
            )
            self.assertEqual(unsupported.returncode, 2)
            self.assertNotIn('"status":"complete"', unsupported.stdout)
            for failure in (
                "PROFILE_PARSER_FAIL",
                "PROFILE_PARSER_CORRUPT",
                "PROFILE_PARSER_NONFINITE",
            ):
                result = subprocess.run(
                    command, env=env | {failure: "1"}, text=True, capture_output=True, timeout=30
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertNotIn('"status":"complete"', result.stdout)


if __name__ == "__main__":
    unittest.main()
