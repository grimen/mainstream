#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Issue #764. Stock deepstream_python_apps scripts run with python3.

No caps hook and no bootstrap injector. Decode uses the RX 7900 XT.
The SSD parser is not part of this story.
"""

from __future__ import annotations

import argparse
import os
import re
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

MARKER = "ISSUE_764_PYTHON_SAMPLES"
PIN = "8ad0349ed7a496fae35ebb21c350641727070b89"
H264_APPS = {
    "deepstream-test1",
    "deepstream-test2",
    "deepstream-test3",
    "deepstream-test4",
    "deepstream-test1-rtsp-out",
    "deepstream-imagedata-multistream",
    "deepstream-nvdsanalytics",
    "deepstream-opticalflow",
    "deepstream-demux-multi-in-multi-out",
    "deepstream-preprocess-test",
    "deepstream-custom-binding-test",
    "runtime_source_add_delete",
}
CV2_APPS = {
    "deepstream-imagedata-multistream",
    "deepstream-segmentation",
    "deepstream-opticalflow",
}
# These two never construct PlatformInfo, so they never call cudaGetDeviceProperties.
GPU_QUERY_APPS = set(H264_APPS) | {"deepstream-segmentation", "deepstream-test1-usbcam"}
GPU_QUERY_APPS -= {"deepstream-opticalflow", "deepstream-custom-binding-test"}


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    raise SystemExit(1)


def assert_render_node() -> None:
    device = Path("/sys/class/drm/renderD128/device")
    try:
        vendor = int((device / "vendor").read_text().strip(), 16)
        pci = int((device / "device").read_text().strip(), 16)
    except OSError as exc:
        fail(f"renderD128 is not the RX 7900 XT: {exc}")
    if vendor != 0x1002 or pci != 0x744c:
        fail(f"renderD128 is {vendor:#x}:{pci:#x}, want 1002:744c")


def resolve_apps(build: Path, explicit: str | None) -> Path:
    if explicit:
        root = Path(explicit).resolve()
    else:
        env = os.environ.get("DEEPSTREAM_PYTHON_APPS")
        root = Path(env).resolve() if env else build / "deepstream_python_apps"
    script = root / "apps/deepstream-test1/deepstream_test_1.py"
    if not script.is_file():
        fail(f"pinned deepstream_python_apps checkout missing: {script}")
    head = subprocess.run(
        ["git", "-C", str(root), "rev-parse", "HEAD"],
        text=True,
        capture_output=True,
        check=False,
    )
    if head.returncode or head.stdout.strip() != PIN:
        fail(f"python apps checkout is not {PIN}: {head.stdout.strip() or head.stderr}")
    return root


def reject_hooks(argv: list[str], env: dict[str, str]) -> None:
    if any("bootstrap" in Path(part).name for part in argv):
        fail(f"launch uses a bootstrap injector: {argv}")
    if env.get("MAINSTREAM_PYDS_VA_HOOK") or env.get("MAINSTREAM_PYDS_BOOTSTRAP_HOOK"):
        fail("launch enables a caps hook or bootstrap hook")


def run(argv: list[str], cwd: Path, env: dict[str, str], timeout: int) -> str:
    reject_hooks(argv, env)
    try:
        result = subprocess.run(
            argv,
            cwd=cwd,
            env=env,
            text=True,
            capture_output=True,
            timeout=timeout,
            check=False,
        )
    except subprocess.TimeoutExpired as exc:
        output = (exc.stdout or "") + (exc.stderr or "")
        fail(f"{Path(argv[1]).name} timed out after {timeout}s:\n{output[-2000:]}")
    output = result.stdout + result.stderr
    if result.returncode:
        fail(f"{Path(argv[1]).name} exit {result.returncode}:\n{output[-2500:]}")
    return output


def run_until(argv: list[str], cwd: Path, env: dict[str, str], timeout: int, pattern: re.Pattern[str]) -> str:
    """Stop a live script once its probe has printed. v4l2src does not EOS."""
    reject_hooks(argv, env)
    proc = subprocess.Popen(
        argv,
        cwd=cwd,
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        bufsize=1,
    )
    assert proc.stdout is not None
    chunks: list[str] = []
    deadline = time.monotonic() + timeout
    matched = False
    try:
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                chunks.append(proc.stdout.read())
                break
            ready, _, _ = select.select([proc.stdout], [], [], 0.2)
            if not ready:
                continue
            line = proc.stdout.readline()
            if line == "":
                break
            chunks.append(line)
            if pattern.search("".join(chunks)):
                matched = True
                proc.send_signal(signal.SIGTERM)
                break
        if proc.poll() is None:
            proc.send_signal(signal.SIGTERM)
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
        else:
            proc.wait(timeout=5)
        chunks.append(proc.stdout.read())
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
    output = "".join(chunks)
    if not matched:
        fail(f"{Path(argv[1]).name} produced no camera frames:\n{output[-2500:]}")
    return output


def generate_clip(work: Path, env: dict[str, str], *, mp4: bool) -> Path:
    path = work / ("clip.mp4" if mp4 else "clip.h264")
    argv = [
        "gst-launch-1.0",
        "-q",
        "videotestsrc",
        "num-buffers=32",
        "pattern=ball",
        "!",
        "video/x-raw,format=NV12,width=320,height=240,framerate=15/1",
        "!",
        "vah264enc",
        "!",
        "h264parse",
        "!",
    ]
    if mp4:
        argv += ["mp4mux", "!"]
    else:
        argv += ["video/x-h264,stream-format=byte-stream,alignment=au", "!"]
    argv += ["filesink", f"location={path}"]
    code = subprocess.run(argv, cwd=work, env=env, capture_output=True, check=False).returncode
    if code or not path.is_file() or path.stat().st_size == 0:
        fail(f"vah264enc clip failed ({path.name}, exit {code})")
    return path


def child_env(repo: Path, build: Path, apps: Path, work: Path) -> dict[str, str]:
    env = os.environ.copy()
    for key in (
        "MAINSTREAM_PYDS_VA_HOOK",
        "MAINSTREAM_PYDS_ACCEPT_VA_CAPS",
        "MAINSTREAM_PYDS_BOOTSTRAP_HOOK",
        "MAINSTREAM_CPU_NVMM_ALIAS",
        "DISPLAY",
        "WAYLAND_DISPLAY",
    ):
        env.pop(key, None)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["PYTHONUNBUFFERED"] = "1"
    env["PYTHONPATH"] = os.pathsep.join((str(work), str(repo / "src/bindings"), str(apps)))
    env["GST_PLUGIN_PATH"] = os.pathsep.join(
        [str(build / "gst-plugins"), env.get("GST_PLUGIN_PATH", "")]
    )
    env["GST_REGISTRY"] = str(work / "registry.bin")
    env["GST_DEBUG_NO_COLOR"] = "1"
    env["GST_DEBUG"] = "nvv4l2decoder:4,GST_ELEMENT_FACTORY:4"
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_VA_RENDER_DEVICE"] = "128"
    env.pop("GST_PLUGIN_FEATURE_RANK", None)
    return env


def prepare(repo: Path, apps: Path, work: Path, build: Path) -> None:
    fixture = repo / "tests/apps/sample_test1/dstest1_pgie_config.txt"
    host = repo / "tests/apps/test2_e2e/host"
    for name in (
        "dstest1_pgie_config.txt",
        "dstest2_pgie_config.txt",
        "dstest3_pgie_config.txt",
        "dstest4_pgie_config.txt",
        "ds_demux_pgie_config.txt",
        "dstest_imagedata_config.txt",
        "dsnvanalytics_pgie_config.txt",
        "dstest_pgie_config.txt",
    ):
        shutil.copyfile(fixture, work / name)
    for name in (
        "dstest2_sgie1_config.txt",
        "dstest2_sgie2_config.txt",
        "dstest2_tracker_config.txt",
        "dstest_sgie1_config.txt",
        "dstest_sgie2_config.txt",
        "dstest_tracker_config.txt",
    ):
        source = host / name if (host / name).is_file() else host / name.replace("dstest_", "dstest2_")
        if name.startswith("dstest_"):
            source = host / {
                "dstest_sgie1_config.txt": "dstest2_sgie1_config.txt",
                "dstest_sgie2_config.txt": "dstest2_sgie2_config.txt",
                "dstest_tracker_config.txt": "dstest2_tracker_config.txt",
            }[name]
        shutil.copyfile(source, work / name)
    for name in ("labels_sgie1.txt", "labels_sgie2.txt"):
        shutil.copyfile(host / name, work / name)
    shutil.copyfile(
        apps / "deepstream-test4/dstest4_msgconv_config.txt", work / "dstest4_msgconv_config.txt"
    )
    parser = build / "tests/bindings/libpyds_analytics_parser.so"
    if not parser.is_file():
        fail(f"analytics parser missing: {parser}")
    template = (repo / "tests/bindings/fixtures/analytics_pgie_config.txt").read_text()
    (work / "dsnvanalytics_pgie_config.txt").write_text(template.replace("@PARSER@", str(parser)))
    shutil.copyfile(host / "dstest2_tracker_config.txt", work / "dsnvanalytics_tracker_config.txt")
    shutil.copyfile(
        apps / "deepstream-nvdsanalytics/config_nvdsanalytics.txt", work / "config_nvdsanalytics.txt"
    )
    shutil.copyfile(
        apps / "deepstream-preprocess-test/config_preprocess.txt", work / "config_preprocess.txt"
    )
    shutil.copyfile(
        repo / "tests/bindings/fixtures/segmentation_pgie_config.txt",
        work / "segmentation_config.txt",
    )
    shutil.copyfile(repo / "tests/bindings/pyds_cv2_compat.py", work / "cv2.py")
    (work / "broker").mkdir()


def check_output(app: str, output: str) -> None:
    if "pyds_va_caps_hook" in output or "MAINSTREAM_PYDS_BOOTSTRAP_HOOK" in output:
        fail(f"{app} output shows a caps hook or bootstrap hook")
    if "ModuleNotFoundError" in output or "Traceback" in output:
        fail(f"{app} traceback:\n{output[-2500:]}")
    if "Decodebin did not pick nvidia decoder plugin" in output:
        fail(f"{app} rejected the decoder pad:\n{output[-2000:]}")
    if app in GPU_QUERY_APPS:
        if "ISSUE_764_HIP name=AMD Radeon RX 7900 XT" not in output:
            fail(f"{app} did not query the RX 7900 XT:\n{output[-2000:]}")
        if "arch=gfx1100" not in output or "pciDeviceID=0x744c" not in output:
            fail(f"{app} HIP line is not the 7900 XT:\n{output[-2000:]}")
        if "integrated=0" not in output:
            fail(f"{app} reported an integrated GPU:\n{output[-1500:]}")
    if app == "deepstream-test1-usbcam":
        if 'creating element "v4l2src"' not in output:
            fail(f"{app} did not open v4l2src:\n{output[-2000:]}")
        if not re.search(r"Frame Number=\d+ Number of Objects=\d+", output):
            fail(f"{app} did not read a camera frame:\n{output[-2000:]}")
    if app in H264_APPS:
        if 'creating element "vah264dec"' not in output:
            fail(f"{app} did not decode with vah264dec:\n{output[-2000:]}")
        if re.search(r'creating element "(?:avdec_h264|openh264dec)"', output):
            fail(f"{app} fell back to a software H.264 decoder")
    if app == "deepstream-test1-usbcam":
        return
    if app == "runtime_source_add_delete":
        if "All sources stopped quitting" not in output and "End-of-stream" not in output:
            fail(f"{app} did not finish:\n{output[-2000:]}")
    elif "End-of-stream" not in output:
        fail(f"{app} did not reach EOS:\n{output[-2000:]}")


def app_argv(app: str, work: Path, h264: Path, mp4: Path) -> list[str]:
    uri = mp4.as_uri()
    apps = {
        "deepstream-test1": [str(h264)],
        "deepstream-test2": [str(h264)],
        "deepstream-test3": [
            "-i",
            uri,
            "--no-display",
            "-c",
            str(work / "dstest3_pgie_config.txt"),
            "-g",
            "nvinfer",
        ],
        "deepstream-test4": [
            "-i",
            str(h264),
            "-p",
            "file-adapter",
            "--conn-str",
            f"file:{work / 'broker'}",
        ],
        "deepstream-test1-usbcam": [],
        "deepstream-test1-rtsp-out": ["-i", str(h264), "-e", "1", "-b", "4000"],
        "deepstream-imagedata-multistream": [uri, uri, str(work / "images")],
        "deepstream-segmentation": [
            str(work / "segmentation_config.txt"),
            str(work.parents[0]),  # replaced below
            str(work / "masks"),
        ],
        "deepstream-nvdsanalytics": [uri],
        "deepstream-opticalflow": [uri, str(work / "flow")],
        "deepstream-demux-multi-in-multi-out": ["-i", uri, uri],
        "deepstream-preprocess-test": ["-i", uri],
        "deepstream-custom-binding-test": [str(h264)],
        "runtime_source_add_delete": [uri],
    }
    return apps[app]


SCRIPTS = {
    "deepstream-test1": "deepstream-test1/deepstream_test_1.py",
    "deepstream-test2": "deepstream-test2/deepstream_test_2.py",
    "deepstream-test3": "deepstream-test3/deepstream_test_3.py",
    "deepstream-test4": "deepstream-test4/deepstream_test_4.py",
    "deepstream-test1-rtsp-out": "deepstream-test1-rtsp-out/deepstream_test1_rtsp_out.py",
    "deepstream-imagedata-multistream": "deepstream-imagedata-multistream/deepstream_imagedata-multistream.py",
    "deepstream-segmentation": "deepstream-segmentation/deepstream_segmentation.py",
    "deepstream-nvdsanalytics": "deepstream-nvdsanalytics/deepstream_nvdsanalytics.py",
    "deepstream-opticalflow": "deepstream-opticalflow/deepstream-opticalflow.py",
    "deepstream-demux-multi-in-multi-out": "deepstream-demux-multi-in-multi-out/deepstream_demux_multi_in_multi_out.py",
    "deepstream-preprocess-test": "deepstream-preprocess-test/deepstream_preprocess_test.py",
    "deepstream-custom-binding-test": "deepstream-custom-binding-test/deepstream_custom_binding_test.py",
    "runtime_source_add_delete": "runtime_source_add_delete/deepstream_rt_src_add_del.py",
    "deepstream-test1-usbcam": "deepstream-test1-usbcam/deepstream_test_1_usb.py",
}


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", required=True)
    parser.add_argument("--build", required=True)
    parser.add_argument("--apps")
    parser.add_argument("--only")
    args = parser.parse_args()
    repo = Path(args.repo).resolve()
    build = Path(args.build).resolve()
    if not (build / "gst-plugins").is_dir():
        fail(f"plugins missing: {build / 'gst-plugins'}")
    assert_render_node()
    apps_root = resolve_apps(build, args.apps)
    apps = apps_root / "apps"
    with tempfile.TemporaryDirectory(prefix="issue-764-") as name:
        work = Path(name)
        env = child_env(repo, build, apps, work)
        prepare(repo, apps, work, build)
        h264 = generate_clip(work, env, mp4=False)
        mp4 = generate_clip(work, env, mp4=True)
        jpeg = repo / "tests/apps/sample_test1/person_clip.jpg"
        if not jpeg.is_file():
            fail(f"segmentation image missing: {jpeg}")
        for app, relative in SCRIPTS.items():
            if args.only and app != args.only:
                continue
            script = apps / relative
            if not script.is_file():
                fail(f"missing upstream script {script}")
            argv = app_argv(app, work, h264, mp4)
            if app == "deepstream-segmentation":
                argv[1] = str(jpeg)
            launch = dict(env)
            if app == "deepstream-test1-usbcam":
                # No /dev/video node on this box, and vivid cannot be loaded.
                # The stock script still opens v4l2src on the path it is given.
                camera = build / "tests/apps/issue_764/libissue764_v4l2.so"
                if not camera.is_file():
                    fail(f"v4l2 capture helper missing: {camera}")
                device = work / "camera"
                launch.pop("GST_V4L2_USE_LIBV4L2", None)
                preload = launch.get("LD_PRELOAD", "")
                launch["LD_PRELOAD"] = str(camera) if not preload else f"{camera} {preload}"
                launch["ISSUE_764_V4L2_DEVICE"] = str(device)
                argv = [str(device)]
            command = [sys.executable, str(script), *argv]
            print(f"launch {' '.join(command)}", flush=True)
            if app == "runtime_source_add_delete":
                timeout = 180
            elif app == "deepstream-opticalflow":
                timeout = 300
            else:
                timeout = 90
            if app == "deepstream-test1-usbcam":
                output = run_until(
                    command,
                    work,
                    launch,
                    timeout,
                    re.compile(r"Frame Number=\d+ Number of Objects=\d+"),
                )
            else:
                output = run(command, work, launch, timeout)
            check_output(app, output)
            if app == "deepstream-opticalflow":
                frames = list((work / "flow").rglob("*.jpg"))
                if not frames:
                    fail(f"{app} wrote no flow frames:\n{output[-2000:]}")
            print(f"PASS {app}", flush=True)
    print(MARKER)
    print("stock python samples ran with no caps hook and no bootstrap injector")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
