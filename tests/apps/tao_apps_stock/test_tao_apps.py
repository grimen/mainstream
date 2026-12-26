#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Unmodified tao_apps run on the RX 7900 XT.

No per-test CUDA or TensorRT stub. nvOCDR is covered by nvocdr_apps and is not launched.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

MARKER = "TAO_APPS_STOCK_TAO_APPS"
OLD_MEDIA = "/tmp/mainstream-tao-suite/tests/fixtures/tao_app_suite/media/tao474.mp4"
HIP_LINE = re.compile(
    r"MAINSTREAM_HIP name=AMD Radeon RX 7900 XT arch=gfx1100 "
    r"pciDeviceID=0x744c integrated=0 device=0"
)


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    raise SystemExit(1)


def stage_fixture(repo: Path, work: Path) -> Path:
    real = repo / "tests/fixtures/tao_app_suite"
    staged = work / "tao_app_suite"
    staged.mkdir()
    for child in real.iterdir():
        if child.name == "configs":
            continue
        (staged / child.name).symlink_to(child)
    configs = staged / "configs"
    configs.mkdir()
    for path in (real / "configs").iterdir():
        if not path.is_file():
            continue
        text = path.read_text(errors="replace")
        if OLD_MEDIA in text:
            (configs / path.name).write_text(
                text.replace(OLD_MEDIA, str(real / "media" / "tao474.mp4"))
            )
        else:
            (configs / path.name).symlink_to(path)
    return staged


def launch_env(repo: Path, build: Path, work: Path) -> dict[str, str]:
    cv2_dir = work / "py"
    cv2_dir.mkdir()
    shutil.copy(repo / "tests/bindings/pyds_cv2_compat.py", cv2_dir / "cv2.py")
    with (cv2_dir / "cv2.py").open("a") as handle:
        handle.write(
            "\nINTER_LINEAR = 1\n"
            "def resize(src, dsize, dst=None, fx=0, fy=0, interpolation=INTER_LINEAR):\n"
            "    image = np.asarray(src)\n"
            "    width, height = int(dsize[0]), int(dsize[1])\n"
            "    if width < 1 or height < 1 or image.size == 0:\n"
            "        raise ValueError('resize size')\n"
            "    y = np.linspace(0, image.shape[0] - 1, height).astype(np.intp)\n"
            "    x = np.linspace(0, image.shape[1] - 1, width).astype(np.intp)\n"
            "    return np.ascontiguousarray(image[y][:, x])\n"
        )
    # The stock MDX script imports torch to print an embedding. This box has
    # no torch install. The module only answers from_dlpack().to("cpu").
    torch_utils = cv2_dir / "torch" / "utils"
    torch_utils.mkdir(parents=True)
    (cv2_dir / "torch" / "__init__.py").write_text("")
    (torch_utils / "__init__.py").write_text("")
    (torch_utils / "dlpack.py").write_text(
        "class _Tensor:\n"
        "    def to(self, _device):\n"
        "        return self\n"
        "    def __str__(self):\n"
        "        return 'tensor'\n"
        "def from_dlpack(_obj):\n"
        "    return _Tensor()\n"
    )
    env = os.environ.copy()
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_VA_RENDER_DEVICE"] = "128"
    env["GST_PLUGIN_PATH"] = str(build / "gst-plugins")
    env["GST_DEBUG"] = "GST_ELEMENT_FACTORY:4,nvv4l2decoder:4"
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    env.pop("MAINSTREAM_PYDS_VA_HOOK", None)
    env.pop("MAINSTREAM_PYDS_BOOTSTRAP_HOOK", None)
    prior = env.get("PYTHONPATH", "")
    env["PYTHONPATH"] = str(cv2_dir) + os.pathsep + str(repo / "src/bindings")
    if prior:
        env["PYTHONPATH"] += os.pathsep + prior
    return env


def run(argv: list[str], cwd: Path, env: dict[str, str], timeout: int) -> str:
    if any("nvocdr" in part for part in argv):
        fail(f"nvOCDR belongs to nvocdr_apps and must not be launched: {argv}")
    if any("amd_cuda_runtime_stub" in part or "cuda_runtime_stub" in part for part in argv):
        fail(f"per-test CUDA stub in the launch: {argv}")
    result = subprocess.run(
        argv,
        cwd=cwd,
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
        check=False,
    )
    if result.returncode != 0:
        fail(f"{Path(argv[0]).name} exit {result.returncode}:\n{result.stdout[-4000:]}")
    return result.stdout


def check_output(name: str, output: str, want_hip: bool, want_eos_text: bool) -> None:
    if "avdec_h264" in output:
        fail(f"{name} decoded with avdec_h264:\n{output[-2000:]}")
    if 'creating element "vah264dec"' not in output:
        fail(f"{name} did not create vah264dec:\n{output[-2000:]}")
    if want_hip and not HIP_LINE.search(output):
        fail(f"{name} did not query the RX 7900 XT:\n{output[-2000:]}")
    if want_eos_text and not (
        "End of stream" in output or "Received EOS" in output or "Got EOS" in output
    ):
        fail(f"{name} did not reach EOS:\n{output[-2000:]}")
    if "Traceback" in output:
        fail(f"{name} raised:\n{output[-2000:]}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--only")
    args = parser.parse_args()
    repo = args.repo.resolve()
    build = args.build.resolve()
    bindir = build / "tests/apps/tao_apps_stock"
    media = repo / "tests/fixtures/tao_app_suite/media/tao474.mp4"
    if not media.is_file():
        fail(f"missing media {media}")

    with tempfile.TemporaryDirectory(prefix="tao-apps-stock-") as raw:
        work = Path(raw)
        staged = stage_fixture(repo, work)
        configs = staged / "configs"
        env = launch_env(repo, build, work)
        uri = f"file://{media}"
        py = repo / "tests/apps/tao_app_suite/py_launch.py"
        apps: list[tuple[str, list[str], bool, bool, int]] = [
            (
                "c_detection",
                [
                    str(bindir / "ds-tao-detection"),
                    "-c",
                    str(configs / "det_pgie.txt"),
                    "-i",
                    uri,
                    "-f",
                ],
                True,
                True,
                180,
            ),
            (
                "c_classifier",
                [
                    str(bindir / "ds-tao-classifier"),
                    "-c",
                    str(configs / "cls_pgie.txt"),
                    "-i",
                    uri,
                    "-f",
                ],
                True,
                True,
                180,
            ),
            (
                "c_segmentation",
                [
                    str(bindir / "ds-tao-segmentation"),
                    "-c",
                    str(configs / "seg_pgie.txt"),
                    "-i",
                    uri,
                    "-f",
                ],
                True,
                True,
                180,
            ),
            (
                "c_pose",
                [str(bindir / "deepstream-pose-classification-app"), str(configs / "pose.yml")],
                True,
                True,
                180,
            ),
            (
                "c_lpr",
                [str(bindir / "deepstream-lpr-app"), str(configs / "c_lpr.yml")],
                True,
                True,
                180,
            ),
            (
                "c_mdx",
                [str(bindir / "deepstream-mdx-perception-app"), "-c", str(configs / "c_mdx.txt")],
                True,
                True,
                180,
            ),
            (
                "c_preprocessing",
                [
                    "gst-launch-1.0",
                    "-e",
                    "filesrc",
                    f"location={media}",
                    "!",
                    "qtdemux",
                    "!",
                    "h264parse",
                    "!",
                    "nvv4l2decoder",
                    "!",
                    "nvdspreprocess",
                    f"config-file={configs / 'preprocess_frame.txt'}",
                    "!",
                    "nvinfer",
                    f"config-file-path={configs / 'det_pgie.txt'}",
                    "!",
                    "fakesink",
                    "sync=false",
                ],
                False,
                True,
                180,
            ),
            (
                "py_detection",
                [
                    sys.executable,
                    str(py),
                    "--app-dir",
                    str(repo / "src/apps/tao_apps/pysm-apps/tao_detection"),
                    "--",
                    str(repo / "src/apps/tao_apps/pysm-apps/tao_detection/deepstream_det_app.py"),
                    str(configs / "py_detection.yml"),
                ],
                False,
                False,
                180,
            ),
            (
                "py_instance_segmentation",
                [
                    sys.executable,
                    str(py),
                    "--show-mask",
                    "--app-dir",
                    str(repo / "src/apps/tao_apps/pysm-apps/tao_detection"),
                    "--",
                    str(repo / "src/apps/tao_apps/pysm-apps/tao_detection/deepstream_det_app.py"),
                    str(configs / "py_instance.yml"),
                ],
                False,
                False,
                180,
            ),
            (
                "py_segmentation",
                [
                    sys.executable,
                    str(py),
                    "--app-dir",
                    str(repo / "src/apps/tao_apps/pysm-apps/tao_segmentation"),
                    "--",
                    str(
                        repo / "src/apps/tao_apps/pysm-apps/tao_segmentation/deepstream_seg_app.py"
                    ),
                    str(configs / "py_segmentation.yml"),
                ],
                False,
                False,
                180,
            ),
            (
                "py_mdx",
                [
                    sys.executable,
                    str(py),
                    "--app-dir",
                    str(
                        repo
                        / "src/apps/tao_apps/pysm-apps/tao_others/deepstream-mdx-perception-app"
                    ),
                    "--",
                    str(
                        repo
                        / "src/apps/tao_apps/pysm-apps/tao_others/deepstream-mdx-perception-app/deepstream_mdx_perception_app.py"
                    ),
                    str(configs / "py_mdx.yml"),
                    "embedding",
                ],
                False,
                False,
                180,
            ),
            (
                "py_pose",
                [
                    sys.executable,
                    str(py),
                    "--app-dir",
                    str(
                        repo
                        / "src/apps/tao_apps/pysm-apps/tao_others/deepstream-pose-classification"
                    ),
                    "--",
                    str(
                        repo
                        / "src/apps/tao_apps/pysm-apps/tao_others/deepstream-pose-classification/deepstream_pose_classification_app.py"
                    ),
                    str(configs / "pose.yml"),
                ],
                False,
                False,
                180,
            ),
            (
                "py_lpr",
                [
                    sys.executable,
                    str(py),
                    "--app-dir",
                    str(repo / "src/apps/tao_apps/pysm-apps/tao_others/deepstream_lpr_app"),
                    "--",
                    str(
                        repo
                        / "src/apps/tao_apps/pysm-apps/tao_others/deepstream_lpr_app/deepstream_lpr_app.py"
                    ),
                    str(configs / "py_lpr.yml"),
                ],
                False,
                False,
                180,
            ),
        ]
        try:
            for name, argv, want_hip, want_eos, timeout in apps:
                if args.only and name != args.only:
                    continue
                print(f"launch {name}", flush=True)
                output = run(argv, staged, env, timeout)
                check_output(name, output, want_hip, want_eos)
                print(f"PASS {name}", flush=True)
        finally:
            for path in (repo / "src/apps/tao_apps").rglob("frame-*.jpg"):
                path.unlink(missing_ok=True)
    print(MARKER)
    print("unmodified tao apps ran with no per-test CUDA stub")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
