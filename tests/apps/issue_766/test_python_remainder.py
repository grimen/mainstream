#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Issue #766. Three stock deepstream_python_apps scripts run unchanged.

No caps hook and no bootstrap injector. Decode uses the RX 7900 XT.
"""

from __future__ import annotations

import argparse
import os
import re
import select
import shutil
import subprocess
import sys
import tempfile
import textwrap
import time
from pathlib import Path

MARKER = "ISSUE_766_PYTHON_REMAINDER"
PIN = "8ad0349ed7a496fae35ebb21c350641727070b89"
HIP_LINE = (
    "MAINSTREAM_HIP name=AMD Radeon RX 7900 XT arch=gfx1100 "
    "pciDeviceID=0x744c integrated=0"
)
RTSP_PORT = 18554
CLIP_BUFFERS = 32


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
    script = root / "apps/common/platform_info.py"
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


def reject_hooks(argv: list[str], env: dict[str, str]) -> None:
    joined = " ".join(argv)
    if "bootstrap" in joined or "amd_cuda" in joined or "cuda_runtime_stub" in joined:
        fail(f"launch is not the stock script: {argv}")
    if env.get("MAINSTREAM_PYDS_VA_HOOK") or env.get("MAINSTREAM_PYDS_BOOTSTRAP_HOOK"):
        fail("launch enables a caps hook or bootstrap hook")


def run(argv: list[str], cwd: Path, env: dict[str, str], timeout: int) -> str:
    """Read the child as it runs. A full pipe stalls a live RTSP encode."""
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
    timed_out = False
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
        else:
            timed_out = True
            proc.terminate()
        if proc.poll() is None:
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
        else:
            proc.wait(timeout=5)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
    output = "".join(chunks)
    if timed_out:
        fail(f"{Path(argv[1]).name} timed out after {timeout}s:\n{output[-2500:]}")
    if proc.returncode:
        fail(f"{Path(argv[1]).name} exit {proc.returncode}:\n{output[-2500:]}")
    return output


def generate_clip(work: Path, env: dict[str, str]) -> Path:
    path = work / "clip.mp4"
    argv = [
        "gst-launch-1.0",
        "-q",
        "videotestsrc",
        f"num-buffers={CLIP_BUFFERS}",
        "pattern=ball",
        "!",
        "video/x-raw,format=NV12,width=320,height=240,framerate=15/1",
        "!",
        "vah264enc",
        "!",
        "h264parse",
        "!",
        "mp4mux",
        "!",
        "filesink",
        f"location={path}",
    ]
    code = subprocess.run(argv, cwd=work, env=env, capture_output=True, check=False).returncode
    if code or not path.is_file() or path.stat().st_size == 0:
        fail(f"vah264enc clip failed (exit {code})")
    return path


def prepare(repo: Path, work: Path) -> None:
    fixture = repo / "tests/apps/sample_test1/dstest1_pgie_config.txt"
    if not fixture.is_file():
        fail(f"nvinfer fixture missing: {fixture}")
    for name in (
        "config_infer_primary_peoplenet.txt",
        "dstest_segmask_config.txt",
        "dstest1_pgie_config.txt",
    ):
        shutil.copyfile(fixture, work / name)
    shutil.copyfile(repo / "tests/bindings/pyds_cv2_compat.py", work / "cv2.py")
    with (work / "cv2.py").open("a", encoding="utf-8") as handle:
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


def start_rtsp(mp4: Path, port: int) -> subprocess.Popen[str]:
    code = textwrap.dedent(
        """
        import sys
        import gi
        gi.require_version("Gst", "1.0")
        gi.require_version("GstRtspServer", "1.0")
        from gi.repository import Gst, GstRtsp, GstRtspServer, GLib
        Gst.init(None)
        server = GstRtspServer.RTSPServer.new()
        server.set_service(sys.argv[2])
        factory = GstRtspServer.RTSPMediaFactory.new()
        location = sys.argv[1].replace('"', "")
        factory.set_launch(
            '( filesrc location="%s" ! qtdemux ! h264parse ! '
            'rtph264pay name=pay0 pt=96 config-interval=1 )' % location)
        factory.set_shared(False)
        factory.set_eos_shutdown(True)
        factory.set_protocols(GstRtsp.RTSPLowerTrans.TCP)
        server.get_mount_points().add_factory("/clip", factory)
        if server.attach(None) == 0:
            raise SystemExit("rtsp attach failed")
        print("RTSP_READY", flush=True)
        GLib.MainLoop().run()
        """
    )
    proc = subprocess.Popen(
        [sys.executable, "-c", code, str(mp4), str(port)],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    assert proc.stdout is not None
    deadline = time.monotonic() + 10
    lines: list[str] = []
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            lines.append(proc.stdout.read())
            fail(f"rtsp server exited:\n{''.join(lines)[-1500:]}")
        line = proc.stdout.readline()
        if not line:
            time.sleep(0.05)
            continue
        lines.append(line)
        if "RTSP_READY" in line:
            return proc
    proc.kill()
    fail(f"rtsp server did not start:\n{''.join(lines)[-1500:]}")
    raise AssertionError("unreachable")


def stop_rtsp(proc: subprocess.Popen[str] | None) -> None:
    if proc is None or proc.poll() is not None:
        return
    proc.terminate()
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=5)


def run_until(argv: list[str], cwd: Path, env: dict[str, str], timeout: int, pattern: re.Pattern[str]) -> str:
    """Stop a live RTSP input once every clip frame has been probed.

    The stock app sets live-source for rtsp://. The finite media's EOS does
    not reach the bus, so the test stops the process after the last frame.
    """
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
                proc.terminate()
                break
        if not matched and proc.poll() is None:
            proc.terminate()
        if proc.poll() is None:
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
    output = "".join(chunks)
    if not matched:
        fail(f"{Path(argv[1]).name} did not finish the RTSP clip:\n{output[-2500:]}")
    return output


def check(name: str, output: str) -> None:
    if "pyds_va_caps_hook" in output or "MAINSTREAM_PYDS_BOOTSTRAP_HOOK" in output:
        fail(f"{name} output shows a caps hook or bootstrap hook")
    if "ModuleNotFoundError" in output or "Traceback" in output:
        fail(f"{name} traceback:\n{output[-2500:]}")
    if "Decodebin did not pick nvidia decoder plugin" in output:
        fail(f"{name} rejected the decoder pad:\n{output[-2000:]}")
    if 'creating element "vah264dec"' not in output:
        fail(f"{name} did not decode with vah264dec:\n{output[-2000:]}")
    if re.search(r'creating element "(?:avdec_h264|openh264dec)"', output):
        fail(f"{name} fell back to a software H.264 decoder")
    if HIP_LINE not in output:
        fail(f"{name} did not query the RX 7900 XT:\n{output[-2000:]}")
    if "integrated=1" in output.split("Is it Integrated GPU?")[-1][:80]:
        fail(f"{name} reported an integrated GPU:\n{output[-1500:]}")
    if name == "rtsp-in-rtsp-out":
        if "Launched RTSP Streaming" not in output:
            fail(f"{name} did not start its RTSP server:\n{output[-2000:]}")
        if not re.search(rf"Frame Number=\s*{CLIP_BUFFERS - 1}\b", output):
            fail(f"{name} did not read the whole RTSP clip:\n{output[-2000:]}")
    else:
        if "End-of-stream" not in output:
            fail(f"{name} did not reach EOS:\n{output[-2000:]}")
        if not re.search(r"Frame Number=\s*\d+", output):
            fail(f"{name} did not print a frame:\n{output[-2000:]}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--apps")
    parser.add_argument("--only")
    args = parser.parse_args()
    repo = args.repo.resolve()
    build = args.build.resolve()
    if not (build / "gst-plugins").is_dir():
        fail(f"plugins missing: {build / 'gst-plugins'}")
    assert_render_node()
    apps = resolve_apps(build, args.apps) / "apps"
    scripts = {
        "redaction": apps / "deepstream-imagedata-multistream-redaction/deepstream_imagedata-multistream_redaction.py",
        "segmask": apps / "deepstream-segmask/deepstream_segmask.py",
        "rtsp-in-rtsp-out": apps / "deepstream-rtsp-in-rtsp-out/deepstream_test1_rtsp_in_rtsp_out.py",
    }
    for name, script in scripts.items():
        if not script.is_file():
            fail(f"missing upstream script {script}")
    server: subprocess.Popen[str] | None = None
    try:
        with tempfile.TemporaryDirectory(prefix="issue-766-") as name:
            work = Path(name)
            env = child_env(repo, build, apps, work)
            prepare(repo, work)
            clip = generate_clip(work, env)
            uri = clip.as_uri()
            jobs = {
                "redaction": [sys.executable, str(scripts["redaction"]), "-i", uri],
                "segmask": [
                    sys.executable,
                    str(scripts["segmask"]),
                    "-i",
                    uri,
                    "-o",
                    str(work / "masks"),
                ],
                "rtsp-in-rtsp-out": [
                    sys.executable,
                    str(scripts["rtsp-in-rtsp-out"]),
                    "-i",
                    f"rtsp://127.0.0.1:{RTSP_PORT}/clip",
                    "-c",
                    "H264",
                    "-b",
                    "4000000",
                ],
            }
            for app, argv in jobs.items():
                if args.only and app != args.only:
                    continue
                if app == "rtsp-in-rtsp-out":
                    server = start_rtsp(clip, RTSP_PORT)
                print(f"launch {' '.join(argv)}", flush=True)
                if app == "rtsp-in-rtsp-out":
                    output = run_until(
                        argv,
                        work,
                        env,
                        180,
                        re.compile(rf"Frame Number=\s*{CLIP_BUFFERS - 1}\b"),
                    )
                else:
                    output = run(argv, work, env, 120)
                check(app, output)
                print(f"PASS {app}", flush=True)
                if server is not None:
                    stop_rtsp(server)
                    server = None
    finally:
        stop_rtsp(server)
    print(MARKER)
    print("redaction, rtsp-in-out, and segmask ran with no caps hook and no bootstrap injector")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
