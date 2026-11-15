#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run the unchanged vLLM reference app and validate its result payload."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
APP_DIR = ROOT / "src/apps/reference_apps/deepstream-vllm-plugin"
APP = APP_DIR / "vllm_ds_app_kafka_publish.py"
SOURCE_SHA256 = {
    APP: "8a436c365b9ce32a14b147da231f98daa206090eb987af9e986a1bf88babcd20",
    APP_DIR / "gstnvvllmvlm.py": "935313052ba60c38ce51ca7394aad1f5f1d9eeb4b52cf0f0fa3da14dea7ac9db",
    APP_DIR
    / "config_loader.py": "6243933c907490b3e44bb3558ce455c937d8ad3883bd245172e8aff94e8e3191",
}
DEFAULT_MODEL = "Qwen/Qwen2.5-VL-3B-Instruct"


def fail(message: str) -> None:
    print(f"FAIL: {message}", flush=True)
    raise SystemExit(1)


def audit_sources() -> None:
    for path, expected in SOURCE_SHA256.items():
        actual = hashlib.sha256(path.read_bytes()).hexdigest()
        if actual != expected:
            fail(f"{path.relative_to(ROOT)} changed: {actual}, want {expected}")
    print(f"SOURCE_AUDIT {len(SOURCE_SHA256)} NVIDIA files match", flush=True)


def write_video(path: Path) -> None:
    result = subprocess.run(
        [
            "gst-launch-1.0",
            "-q",
            "videotestsrc",
            "num-buffers=8",
            "pattern=ball",
            "!",
            "video/x-raw,format=NV12,width=320,height=240,framerate=8/1",
            "!",
            "vah264enc",
            "!",
            "h264parse",
            "!",
            "mp4mux",
            "!",
            "filesink",
            f"location={path}",
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        check=False,
        timeout=60,
    )
    if result.returncode != 0 or not path.is_file() or path.stat().st_size == 0:
        fail(f"could not generate finite video: {result.stdout}")


def write_config(work: Path, model: str) -> None:
    (work / "config.yaml").write_text(
        f"""model:
  path: {json.dumps(model)}
  max_model_len: 4096
  trust_remote_code: true
  gpu_memory_utilization: 0.65
  gpu_id: 0
  video_mode: 0
  tensor_format: numpy
segment:
  length_sec: 1
  overlap_sec: 0
  subsample_interval: 1
  selection_fps: 1
inference:
  user_prompt: Describe the image briefly.
  max_tokens: 8
  temperature: 0.0
pipeline:
  queue_maxsize: 4
  max_wait_timeout: 300
video:
  default_fps_numerator: 8
  default_fps_denominator: 1
"""
    )


def payloads(output: str) -> list[dict]:
    found = []
    offset = 0
    decoder = json.JSONDecoder()
    while True:
        marker = output.find("Value: ", offset)
        if marker < 0:
            return found
        try:
            value, end = decoder.raw_decode(output[marker + 7 :].lstrip())
        except json.JSONDecodeError as exc:
            fail(f"invalid dry-run JSON: {exc}")
        if not isinstance(value, dict):
            fail("dry-run value is not a JSON object")
        found.append(value)
        offset = marker + 7 + end


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--venv", type=Path, required=True)
    parser.add_argument("--model", default=DEFAULT_MODEL)
    parser.add_argument("--audit-only", action="store_true")
    args = parser.parse_args()
    build = args.build.resolve()
    venv = args.venv.resolve()
    audit_sources()
    if args.audit_only:
        return
    python = venv / "bin/python"
    if not python.is_file():
        print("SKIP: isolated AMD vLLM venv is absent", flush=True)
        return
    if not Path("/dev/kfd").exists() or not Path("/dev/dri/renderD128").exists():
        print("SKIP: AMD render devices are absent", flush=True)
        return
    for plugin in ("vah264enc", "h264parse", "mp4mux"):
        subprocess.run(
            ["gst-inspect-1.0", plugin],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

    with tempfile.TemporaryDirectory(prefix="mainstream-vllm-") as tmp:
        work = Path(tmp)
        clip = work / "input.mp4"
        write_video(clip)
        write_config(work, args.model)
        python_sites = subprocess.check_output(
            [
                python,
                "-c",
                "import sysconfig; print(sysconfig.get_paths()['purelib']); "
                "print(sysconfig.get_path('purelib', vars={'base': '/usr', 'platbase': '/usr'}))",
            ],
            text=True,
        ).splitlines()
        site, system_site = map(Path, python_sites)
        gst_python_site = Path(os.environ.get("GST_PYTHON_SITE", site))
        plugin_paths = [str(build / "gst-plugins")]
        gst_python_plugins = gst_python_site.parents[1] / "gstreamer-1.0"
        if gst_python_plugins.is_dir():
            plugin_paths.append(str(gst_python_plugins))
        env = os.environ.copy()
        env.update(
            {
                "CUDA_VISIBLE_DEVICES": "0",
                "HIP_VISIBLE_DEVICES": "0",
                "MAINSTREAM_VA_RENDER_DEVICE": "128",
                "GST_PLUGIN_PATH": os.pathsep.join(plugin_paths),
                "GST_REGISTRY": str(work / "registry.bin"),
                "GST_DEBUG_NO_COLOR": "1",
                "FLASH_ATTENTION_TRITON_AMD_ENABLE": "TRUE",
                "HF_HOME": str(build / "vllm-hf-cache"),
                "TOKENIZERS_PARALLELISM": "false",
                "PYTHONPATH": os.pathsep.join(
                    [
                        str(gst_python_site),
                        str(APP_DIR),
                        str(ROOT / "src/bindings"),
                        str(site / "_rocm_sdk_core/share/amd_smi"),
                        str(system_site),
                    ]
                ),
            }
        )
        log_path = work / "app.log"
        with log_path.open("w") as log:
            result = subprocess.run(
                [str(python), str(APP), str(clip), "--dry-run", "--converter-mode", "default"],
                cwd=work,
                env=env,
                stdin=subprocess.DEVNULL,
                stdout=log,
                stderr=subprocess.STDOUT,
                text=True,
                check=False,
                timeout=3600,
            )
        result.stdout = log_path.read_text()
    sys.stdout.write(result.stdout)
    if result.returncode != 0:
        fail(f"unchanged vLLM app exited {result.returncode}")
    if "End-of-stream" not in result.stdout:
        fail("unchanged vLLM app did not reach EOS")
    messages = payloads(result.stdout)
    if not messages:
        fail("no vlm-result dry-run payload")
    for message in messages:
        if not isinstance(message.get("stream_id"), int):
            fail("payload stream_id is not an integer")
        segment = message.get("segment")
        if (
            not isinstance(segment, dict)
            or segment.get("start_time") is None
            or segment.get("end_time") is None
        ):
            fail("payload lacks segment start/end")
        if not isinstance(message.get("result"), str) or not message["result"].strip():
            fail("payload contains no real model result")
    print(f"VLLM_STOCK_APP_EOS payload={json.dumps(messages[0])}", flush=True)


if __name__ == "__main__":
    main()
