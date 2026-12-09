#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""AMD acceptance for the unmodified TritonBackendEnsemble sample.

There is no skip path. The ctest launches deepstream-app on the committed
config. HIP_VISIBLE_DEVICES=0 is set only on that child. The joined stream id
and backend count are read from the TRITON_ENSEMBLE_JOIN lines that nvinferserver
prints after ensemble_join. A missing runtime, the wrong GPU, an ORT session,
or EOS without those lines fails the process.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import signal
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "triton_ensemble"))
from validate_trace import validate_capture  # noqa: E402

JOIN_RE = re.compile(
    r"^TRITON_ENSEMBLE_JOIN stream=(-?\d+) count=(-?\d+) "
    r"vehicle_make=(\S*) vehicle_make_score=(\S+) "
    r"vehicle_type=(\S*) vehicle_type_score=(\S+)\s*$"
)
REQUIRED_PLUGINS = (
    "gstnvinferserver.so",
    "gstnvtracker.so",
    "gstnvurisrcbin.so",
    "gstnvmultistream.so",
    "gstnvv4l2dec.so",
    "gstnvdsosd.so",
    "gstnvmultistreamtiler.so",
    "gstnvvideoconvert.so",
)
FORBIDDEN = (
    "ENSEMBLE_JOIN_COUNT_JOIN_ERROR",
    "trying ORT",
    "ORT session",
    "libonnxruntime",
    "CPUExecutionProvider",
    "ERROR from element",
    "ASSERT(",
)


def fail(message: str) -> None:
    print(f"FAIL ensemble_join_count_amd: {message}", file=sys.stderr)
    raise SystemExit(1)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def kfd_pids() -> set[int]:
    proc = subprocess.run(["fuser", "/dev/kfd"], capture_output=True, text=True)
    text = (proc.stdout or "") + (proc.stderr or "")
    return {int(match) for match in re.findall(r"\d+", text)}


def wait_kfd_idle(timeout_s: float) -> None:
    deadline = time.monotonic() + timeout_s
    while True:
        busy = kfd_pids()
        if not busy:
            return
        if time.monotonic() >= deadline:
            fail(f"/dev/kfd still busy: {sorted(busy)}")
        time.sleep(0.05)


def ppid(pid: int) -> int | None:
    try:
        text = Path(f"/proc/{pid}/status").read_text(encoding="utf-8")
    except OSError:
        return None
    for line in text.splitlines():
        if line.startswith("PPid:"):
            return int(line.split()[1])
    return None


def is_under(pid: int, root: int) -> bool:
    seen: set[int] = set()
    current: int | None = pid
    while current and current not in seen:
        if current == root:
            return True
        seen.add(current)
        parent = ppid(current)
        if parent in (None, 0, 1):
            return False
        current = parent
    return False


def gpu_identity() -> tuple[str, str]:
    sysfs = Path("/sys/class/drm/renderD128/device")
    vendor = (sysfs / "vendor").read_text().strip()
    device = (sysfs / "device").read_text().strip()
    pci = os.path.basename(os.path.realpath(sysfs))
    display = Path("/sys/class/drm/renderD129/device")
    display_device = (display / "device").read_text().strip() if display.is_dir() else ""
    if vendor.lower() != "0x1002" or device.lower() != "0x744c":
        fail(f"renderD128 is not the 7900 XT (vendor={vendor} device={device} pci={pci})")
    if display_device.lower() in ("", "0x744c"):
        fail(f"renderD129 is not a separate display GPU (device={display_device})")
    rocminfo_env = os.environ.copy()
    rocminfo_env.pop("HIP_VISIBLE_DEVICES", None)
    rocminfo = subprocess.run(
        ["/opt/rocm/bin/rocminfo"],
        capture_output=True,
        text=True,
        check=False,
        env=rocminfo_env,
    )
    if rocminfo.returncode != 0:
        fail(f"rocminfo exited {rocminfo.returncode}")
    gpus = [
        block
        for block in rocminfo.stdout.split("*******")
        if re.search(r"Device Type:\s+GPU\b", block)
    ]
    if not gpus or "gfx1100" not in gpus[0] or "0x744c" not in gpus[0].lower():
        fail("HIP device 0 is not the 7900 XT gfx1100")
    if "780M" in gpus[0] or "gfx1103" in gpus[0]:
        fail("HIP device 0 is the display GPU")
    print(
        "\n".join(
            [
                "renderD128",
                f"vendor {vendor}",
                f"device {device}",
                f"pci {pci}",
                "1002:744C",
                "gfx1100",
                "Chip ID: 0x744c",
                f"display_device {display_device}",
            ]
        ),
        flush=True,
    )
    return vendor.lower(), device.lower()


def pinned_sources(sample: Path, manifest: dict) -> dict[Path, str]:
    pinned: dict[Path, str] = {}
    for relative, expected in manifest["source_config_sha256"].items():
        path = sample / ("triton_model_repo/" + relative if relative.endswith(".pbtxt") else relative)
        if sha256(path) != expected:
            fail(f"unmodified source config hash mismatch: {relative}")
        pinned[path] = expected
        print(f"pin {relative} {expected}")
    for relative, expected in manifest["source_impl_sha256"].items():
        path = sample / relative
        if sha256(path) != expected:
            fail(f"unmodified source implementation hash mismatch: {relative}")
        pinned[path] = expected
        print(f"pin {relative} {expected}")
    return pinned


def assert_unmodified(pinned: dict[Path, str]) -> None:
    for path, expected in pinned.items():
        if sha256(path) != expected:
            fail(f"sample source changed during the run: {path}")


def parse_events(text: str) -> dict:
    batches: list[dict] = []
    current: list[dict] | None = None
    for line in text.splitlines():
        if line.startswith("TRITON_ENSEMBLE_BATCH"):
            current = []
            batches.append({"requests": current})
            continue
        match = JOIN_RE.match(line)
        if not match:
            continue
        if current is None:
            current = []
            batches.append({"requests": current})
        current.append(
            {
                "stream_id": int(match.group(1)),
                "count": int(match.group(2)),
                "vehicle_make": match.group(3),
                "vehicle_make_score": float(match.group(4)),
                "vehicle_type": match.group(5),
                "vehicle_type_score": float(match.group(6)),
            }
        )
    return {
        "origin": "deepstream-app:TritonBackendEnsemble",
        "batches": batches,
        "eos": "Received EOS" in text,
    }


def launch(app: Path, config: Path, sample: Path, plugin_dir: Path, cache: Path, root: Path, env_paths: dict[str, str]) -> tuple[str, int]:
    env = os.environ.copy()
    env.pop("HIP_VISIBLE_DEVICES", None)
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    env.pop("MAINSTREAM_INFER_PROVIDER", None)
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_SAMPLE_ROOT"] = str(root)
    env["MAINSTREAM_MXR_CACHE"] = str(cache)
    env["GST_PLUGIN_PATH"] = str(plugin_dir)
    env["GST_REGISTRY"] = str(root.parent / "registry.bin")
    env["LC_ALL"] = "C"
    env["GST_DEBUG_NO_COLOR"] = "1"
    for key, value in env_paths.items():
        env[key] = value
    lib = "/opt/rocm/lib"
    previous = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = lib if not previous else lib + ":" + previous
    proc = subprocess.Popen(
        ["timeout", "-k", "20", "600", str(app), "-c", str(config)],
        cwd=sample,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        stdin=subprocess.DEVNULL,
        text=True,
        start_new_session=True,
    )
    saw = {"pid": 0}
    chunks: list[str] = []

    def watch_kfd() -> None:
        while proc.poll() is None:
            for pid in kfd_pids():
                if is_under(pid, proc.pid):
                    saw["pid"] = pid
            time.sleep(0.05)
        for pid in kfd_pids():
            if is_under(pid, proc.pid):
                saw["pid"] = pid

    def read_stdout() -> None:
        chunks.append(proc.stdout.read() if proc.stdout is not None else "")

    watcher = threading.Thread(target=watch_kfd, daemon=True)
    reader = threading.Thread(target=read_stdout, daemon=True)
    watcher.start()
    reader.start()
    try:
        proc.wait(timeout=640)
    except subprocess.TimeoutExpired:
        os.killpg(proc.pid, signal.SIGKILL)
        proc.wait()
        reader.join(timeout=5)
        sys.stdout.write(chunks[0] if chunks else "")
        fail("deepstream-app exceeded 640s")
    reader.join(timeout=30)
    watcher.join()
    output = chunks[0] if chunks else ""
    sys.stdout.write(output)
    if proc.returncode != 0:
        fail(f"deepstream-app exited {proc.returncode}")
    if not saw["pid"]:
        fail(f"deepstream-app pid {proc.pid} never opened /dev/kfd")
    print(f"kfd_pid {saw['pid']}", flush=True)
    return output, saw["pid"]


def main() -> None:
    if len(sys.argv) != 8:
        fail(
            "usage: run_acceptance.py <deepstream-app> <gst-plugins> <backend.so> "
            "<processor.so> <tracker.so> <repo> <mxr-cache>"
        )
    app = Path(sys.argv[1]).resolve()
    plugin_dir = Path(sys.argv[2]).resolve()
    backend = Path(sys.argv[3]).resolve()
    processor = Path(sys.argv[4]).resolve()
    tracker = Path(sys.argv[5]).resolve()
    repo = Path(sys.argv[6]).resolve()
    cache = Path(sys.argv[7]).resolve()
    if os.environ.get("HIP_VISIBLE_DEVICES") not in (None, ""):
        fail("parent ctest must not set HIP_VISIBLE_DEVICES")
    if not Path("/dev/dri/renderD128").exists() or not Path("/dev/kfd").exists():
        fail("RX 7900 XT render node or /dev/kfd is absent")
    for path in (app, backend, processor, tracker):
        if not path.is_file():
            fail(f"missing built artifact {path}")
        if not str(path).startswith(str(repo)):
            fail(f"{path} is outside {repo}")
    if not str(plugin_dir).startswith(str(repo)):
        fail(f"plugin dir {plugin_dir} is outside {repo}")
    for name in REQUIRED_PLUGINS:
        if not (plugin_dir / name).is_file():
            fail(f"missing {plugin_dir / name}")
    sample = repo / "src/apps/sample_apps/TritonBackendEnsemble"
    config = sample / "deepstream_app_config_triton_backend_ensemble.txt"
    manifest = json.loads((repo / "tests/fixtures/triton_ensemble/manifest.json").read_text(encoding="utf-8"))
    fixtures = repo / "tests/fixtures/triton_ensemble"
    models = {
        "required_media_sha256": fixtures / "sample_1080p_h264.mp4",
        "required_primary_model_sha256": fixtures / "primary.onnx",
        "required_vehicle_make_model_sha256": fixtures / "vehicle_make.onnx",
        "required_vehicle_type_model_sha256": fixtures / "vehicle_type.onnx",
    }
    for name, path in models.items():
        if sha256(path) != manifest[name]:
            fail(f"pinned fixture hash mismatch: {path.name}")
        print(f"pin {path.name} {manifest[name]}")
    print(f"app {sha256(app)}")
    print(f"backend_so {sha256(backend)}")
    print(f"processor_so {sha256(processor)}")
    print(f"tracker_so {sha256(tracker)}")
    pinned = pinned_sources(sample, manifest)
    vendor, device = gpu_identity()
    wait_kfd_idle(5)
    cache.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="ensemble_join_count-") as temp_name:
        temp = Path(temp_name)
        root = temp / "sample-root"
        media = root / "samples" / "streams" / "sample_1080p_h264.mp4"
        media.parent.mkdir(parents=True)
        media.symlink_to(models["required_media_sha256"])
        lib_dir = root / "lib"
        lib_dir.mkdir()
        (lib_dir / "libnvds_nvmultiobjecttracker.so").symlink_to(tracker)
        output, _pid = launch(
            app,
            config,
            sample,
            plugin_dir,
            cache,
            root,
            {
                "TRITON_ENSEMBLE_PRIMARY_MODEL": str(models["required_primary_model_sha256"]),
                "TRITON_ENSEMBLE_VEHICLE_MAKE_MODEL": str(models["required_vehicle_make_model_sha256"]),
                "TRITON_ENSEMBLE_VEHICLE_TYPE_MODEL": str(models["required_vehicle_type_model_sha256"]),
                "TRITON_ENSEMBLE_BACKEND_SO": str(backend),
                "TRITON_ENSEMBLE_PROCESSOR_SO": str(processor),
            },
        )
    assert_unmodified(pinned)
    for phrase in FORBIDDEN:
        if phrase in output:
            fail(f"ensemble log contains {phrase!r}")
    if "Received EOS" not in output:
        fail("deepstream-app did not reach EOS")
    capture = parse_events(output)
    try:
        validate_capture(
            capture,
            score_tolerance=manifest["classification_score_tolerance"],
            expected_stream_ids=manifest["stream_ids"],
            min_distinct_counts=manifest["min_distinct_counts_per_stream"],
        )
    except ValueError as error:
        fail(str(error))
    sequences: dict[int, list[int]] = {stream_id: [] for stream_id in manifest["stream_ids"]}
    makes: set[str] = set()
    types: set[str] = set()
    for batch in capture["batches"]:
        for request in batch["requests"]:
            sequences[request["stream_id"]].append(request["count"])
            makes.add(request["vehicle_make"])
            types.add(request["vehicle_type"])
    stream_text = ",".join(
        f"{stream_id}:{'>'.join(str(count) for count in sequences[stream_id])}"
        for stream_id in manifest["stream_ids"]
    )
    print(
        "ensemble_join_count_amd PASS "
        f"streams={stream_text} "
        f"vehicle_make={','.join(sorted(makes))} "
        f"vehicle_type={','.join(sorted(types))} "
        f"device={vendor[2:]}:{device[2:]} gfx1100 renderD128",
        flush=True,
    )
    wait_kfd_idle(20)


if __name__ == "__main__":
    try:
        main()
    except OSError as error:
        fail(str(error))
