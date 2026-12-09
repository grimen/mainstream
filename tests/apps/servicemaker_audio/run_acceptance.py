#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""AMD acceptance for both unmodified PyServiceMaker audio samples.

There is no skip path. The ctest launches the shipped flow and pipeline
scripts, serially, on one generated WAV. A missing plugin, a busy KFD, the
wrong GPU, an ORT or CPU session, EOS without a label, or disagreement
between the two scripts fails the process.
"""
from __future__ import annotations

import hashlib
import math
import os
import re
import signal
import struct
import subprocess
import sys
import tempfile
import threading
import time
import wave
from pathlib import Path

RATE = 44100
SECONDS = 11
FRAME = 441000
HOP = 110250
SOURCES = 2
REQUIRED_PLUGINS = (
    "gstnvinferaudio.so",
    "gstnvmultistream.so",
    "gstnvurisrcbin.so",
)
UNMODIFIED = (
    "src/apps/reference_apps/pyservicemaker_sample_apps/flow_api/deepstream_audio_test_app/deepstream_audio_test.py",
    "src/apps/reference_apps/pyservicemaker_sample_apps/flow_api/deepstream_audio_test_app/config_infer_audio_sonyc.txt",
    "src/apps/reference_apps/pyservicemaker_sample_apps/pipeline_api/deepstream_audio_test_app/deepstream_audio_test.py",
    "src/apps/reference_apps/pyservicemaker_sample_apps/pipeline_api/deepstream_audio_test_app/config_infer_audio_sonyc.txt",
)
FORBIDDEN = (
    "no audio inference provider available",
    "trying ORT",
    "ORT session",
    "libonnxruntime",
    "dummy passthrough",
    "dummy NvDsObjectMeta",
    "CPUExecutionProvider",
    "wait timed out",
)
BATCH_LINE = re.compile(r"Audio inference batch (\d+): (.+)")
COMPILE_LINE = re.compile(r"audio onnx compiled backend=(\S+)(?: target=(\S+))?")


def fail(message: str) -> None:
    print(f"FAIL servicemaker_audio_amd: {message}", file=sys.stderr)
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
    # fuser appends an access letter, so a live pid looks like "402743m".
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


def windows_per_source() -> int:
    """Complete framesize windows in the generated file. The hop after the
    first 441000 samples needs 551250 samples, and an 11 s file has 485100."""
    samples = RATE * SECONDS
    count = 0
    start = 0
    while start + FRAME <= samples:
        count += 1
        start += HOP
    if count != 1 or samples != 485100:
        fail(f"window fixture drifted: samples={samples} windows={count}")
    return count


def gpu_identity() -> None:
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
        )
    )


def make_wav(path: Path) -> str:
    with wave.open(str(path), "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(RATE)
        for second in range(SECONDS):
            chunk = bytearray()
            for sample in range(RATE):
                moment = second + sample / RATE
                value = int(
                    12000
                    * (
                        math.sin(2 * math.pi * 440 * moment)
                        + 0.35 * math.sin(2 * math.pi * 880 * moment)
                    )
                )
                chunk.extend(struct.pack("<h", max(-32768, min(32767, value))))
            wav.writeframes(chunk)
    return sha256(path)


def snapshot(repo: Path) -> dict[Path, str]:
    pinned: dict[Path, str] = {}
    for relative in UNMODIFIED:
        path = repo / relative
        if not path.is_file():
            fail(f"missing unmodified file {relative}")
        pinned[path] = sha256(path)
        print(f"pin {relative} {pinned[path]}")
    return pinned


def assert_unmodified(pinned: dict[Path, str]) -> None:
    for path, digest in pinned.items():
        if sha256(path) != digest:
            fail(f"unmodified file changed: {path}")


def labels_from(output: str, known: set[str]) -> list[str]:
    for phrase in FORBIDDEN:
        if phrase in output:
            fail(f"audio log contains {phrase!r}")
    found: list[str] = []
    batches = 0
    for match in BATCH_LINE.finditer(output):
        batches += 1
        body = match.group(2).strip()
        # The printer runs on every mux buffer. Buffers before a full
        # framesize window have no classifier meta yet.
        if body == "no labels above threshold":
            continue
        parts = [part.strip() for part in body.split(",") if part.strip()]
        for part in parts:
            if part not in known:
                fail(f"label {part!r} is not in the SONYC labelfile")
        found.extend(parts)
    if batches == 0:
        fail("no Audio inference batch line")
    if not found:
        fail("every audio batch was below the classifier threshold")
    return found


def compile_identity(output: str) -> str:
    """Name the backend that compiled the ONNX, from the plugin log only."""
    found: list[str] = []
    for match in COMPILE_LINE.finditer(output):
        backend, target = match.group(1), match.group(2)
        if backend == "libmigraphx_c" and target == "gpu":
            found.append("libmigraphx_c target=gpu")
        elif backend == "ort-migraphx-ep" and not target:
            found.append("ort-migraphx-ep")
        else:
            fail(f"ONNX compiled on a rejected backend: {match.group(0)}")
    if not found:
        fail("child log does not name the ONNX compile backend")
    if len(set(found)) != 1:
        fail(f"compile backend disagreed inside one app: {found}")
    return found[0]


def launch(api: str, app_dir: Path, config: Path, wav: Path, plugin_dir: Path, repo: Path, cache: Path) -> tuple[str, int]:
    env = os.environ.copy()
    env.pop("HIP_VISIBLE_DEVICES", None)
    env["HIP_VISIBLE_DEVICES"] = "0"
    env.pop("MAINSTREAM_INFER_PROVIDER", None)
    env["GST_PLUGIN_PATH"] = str(plugin_dir)
    env["PYTHONPATH"] = str(repo / "src/bindings")
    env["PYTHONUNBUFFERED"] = "1"
    env["USE_NEW_NVSTREAMMUX"] = "yes"
    env["MAINSTREAM_MXR_CACHE"] = str(cache)
    env["GST_DEBUG"] = "nvinferaudio:4"
    env["GST_DEBUG_NO_COLOR"] = "1"
    lib = "/opt/rocm/lib"
    previous = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = lib if not previous else lib + ":" + previous
    proc = subprocess.Popen(
        [
            sys.executable,
            "deepstream_audio_test.py",
            "--infer-config",
            str(config),
            str(wav),
            str(wav),
        ],
        cwd=app_dir,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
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
        proc.wait(timeout=400)
    except subprocess.TimeoutExpired:
        os.killpg(proc.pid, signal.SIGKILL)
        proc.wait()
        reader.join(timeout=5)
        sys.stdout.write(chunks[0] if chunks else "")
        fail(f"{api} exceeded 400s")
    reader.join(timeout=30)
    watcher.join()
    output = chunks[0] if chunks else ""
    if proc.returncode != 0:
        sys.stdout.write(output)
        fail(f"{api} exited {proc.returncode}")
    if not saw["pid"]:
        sys.stdout.write(output)
        fail(f"{api} pid {proc.pid} never opened /dev/kfd")
    print(f"{api}: EOS exit=0")
    print(f"kfd_pid {saw['pid']}")
    return output, saw["pid"]


def main() -> None:
    if len(sys.argv) != 3:
        fail("usage: run_acceptance.py <gst-plugins> <repo>")
    plugin_dir = Path(sys.argv[1]).resolve()
    repo = Path(sys.argv[2]).resolve()
    if os.environ.get("HIP_VISIBLE_DEVICES") not in (None, ""):
        fail("parent ctest must not set HIP_VISIBLE_DEVICES")
    if not Path("/dev/dri/renderD128").exists() or not Path("/dev/kfd").exists():
        fail("RX 7900 XT render node or /dev/kfd is absent")
    if not str(plugin_dir).startswith(str(repo)):
        fail(f"plugin dir {plugin_dir} is outside {repo}")
    for name in REQUIRED_PLUGINS:
        plugin = plugin_dir / name
        if not plugin.is_file():
            fail(f"missing {plugin}")
    shim = repo / "src/bindings/pyds_lite/_shim"
    if not any(shim.glob("*pyds_shim*")):
        fail(f"pyds_shim was not built in {shim}")
    pinned = snapshot(repo)
    gpu_identity()
    wait_kfd_idle(5)
    expected = windows_per_source() * SOURCES
    flow_dir = repo / "src/apps/reference_apps/pyservicemaker_sample_apps/flow_api/deepstream_audio_test_app"
    pipe_dir = repo / "src/apps/reference_apps/pyservicemaker_sample_apps/pipeline_api/deepstream_audio_test_app"
    probe = repo / "tests/libs/gstelements/nvinferaudio/generate_sonyc_probe.py"
    with tempfile.TemporaryDirectory(prefix="servicemaker_audio-") as temp_name:
        temp = Path(temp_name)
        generated = subprocess.run(
            [sys.executable, str(probe), str(temp), str(flow_dir / "config_infer_audio_sonyc.txt")],
            capture_output=True,
            text=True,
            check=False,
            timeout=60,
        )
        if generated.returncode != 0:
            sys.stdout.write(generated.stdout + generated.stderr)
            fail(f"SONYC probe generator exited {generated.returncode}")
        config = temp / "config_infer_audio_sonyc.txt"
        label_path = temp / "audio_labels.txt"
        model = temp / "sonyc_interface_probe.onnx"
        if not config.is_file() or not label_path.is_file() or not model.is_file():
            fail("probe generator did not write the ONNX, labels, and config copy")
        known = {line.strip() for line in label_path.read_text(encoding="utf-8").splitlines() if line.strip()}
        if len(known) != 31:
            fail(f"labelfile has {len(known)} names")
        shipped = (flow_dir / "config_infer_audio_sonyc.txt").read_text(encoding="utf-8")
        rewritten = config.read_text(encoding="utf-8")
        if "onnx-file=" + str(model) not in rewritten or "labelfile-path=" + str(label_path) not in rewritten:
            fail("generated config did not retarget onnx-file and labelfile-path")
        if shipped.replace(
            "onnx-file=/opt/nvidia/deepstream/deepstream/samples/models/SONYC_Audio_Classifier/sonyc_audio_classify.onnx",
            "onnx-file=" + str(model),
        ).replace(
            "labelfile-path=/opt/nvidia/deepstream/deepstream/samples/models/SONYC_Audio_Classifier/audio_labels.txt",
            "labelfile-path=" + str(label_path),
        ) != rewritten:
            fail("generated config changed more than the model and label paths")
        wav = temp / "synthetic-11s.wav"
        wav_hash = make_wav(wav)
        print(f"wav {wav_hash}")
        outcomes: dict[str, list[str]] = {}
        compiled: dict[str, str] = {}
        for api, app_dir in (("flow_api", flow_dir), ("pipeline_api", pipe_dir)):
            wait_kfd_idle(15)
            cache = temp / "mxr" / api
            cache.mkdir(parents=True)
            output, _pid = launch(api, app_dir, config, wav, plugin_dir, repo, cache)
            sys.stdout.write(output)
            if output and not output.endswith("\n"):
                print()
            identity = compile_identity(output)
            found = labels_from(output, known)
            if len(found) < expected:
                fail(f"{api} printed {len(found)} labels, expected at least {expected}")
            outcomes[api] = found
            compiled[api] = identity
            print(f"{api} labels {','.join(found)}")
            print(f"{api} compile {identity}")
        if sorted(outcomes["flow_api"]) != sorted(outcomes["pipeline_api"]):
            fail(
                "flow and pipeline labels disagree: "
                f"{outcomes['flow_api']} vs {outcomes['pipeline_api']}"
            )
        if compiled["flow_api"] != compiled["pipeline_api"]:
            fail(
                "flow and pipeline compile backends disagree: "
                f"{compiled['flow_api']} vs {compiled['pipeline_api']}"
            )
        backend = compiled["flow_api"]
    assert_unmodified(pinned)
    flow_labels = ",".join(outcomes["flow_api"])
    pipe_labels = ",".join(outcomes["pipeline_api"])
    print(
        "servicemaker_audio_amd PASS "
        f"flow={flow_labels} pipeline={pipe_labels} windows={expected} "
        f"backend={backend} device=1002:744c gfx1100 renderD128"
    )


if __name__ == "__main__":
    main()
