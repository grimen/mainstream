#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
import argparse
import hashlib
import json
import subprocess
from pathlib import Path


def sha256(path):
    file = Path(path)
    if not file.is_file():
        return None
    digest = hashlib.sha256()
    with file.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def compiled_cache(root):
    return [
        {"path": str(path.relative_to(root)), "sha256": sha256(path)}
        for path in sorted((root / "amd" / "mxr-cache").glob("*.mxr"))
    ]


def compiled_engine(root, model, batch):
    # Provider v3 cache format at the revision recorded by this series.
    digest = 1469598103934665603
    for byte in (root / "assets" / model).read_bytes():
        digest = ((digest ^ byte) * 1099511628211) & ((1 << 64) - 1)
    path = (
        root / "amd" / "mxr-cache" / (f"v3_{digest:x}_{batch}_3_640_640__b{batch}_fp16_oc0_c0.mxr")
    )
    if not path.is_file():
        raise SystemExit(f"compiled FP16 device engine is unavailable: {path}")
    return path


def probe(command):
    try:
        result = subprocess.run(command, text=True, capture_output=True, timeout=30, check=False)
        return {
            "command": command,
            "returncode": result.returncode,
            "stdout": result.stdout.strip(),
            "stderr": result.stderr.strip(),
        }
    except (OSError, subprocess.TimeoutExpired) as error:
        return {"command": command, "error": str(error)}


def recorded_gpus(environment, runtime):
    """Return the GPU names a series' own environment probes recorded."""
    probes = environment.get("probes", []) if isinstance(environment, dict) else []
    tool = "rocminfo" if runtime == "amd" else "nvidia-smi"
    names = []
    for item in probes:
        command = item.get("command") or [""]
        if Path(command[0]).name != tool or item.get("returncode") != 0:
            continue
        lines = (item.get("stdout") or "").splitlines()
        if runtime == "nvidia":
            names.extend(line.split(",")[0].strip() for line in lines if line.strip())
            continue
        marketing = None
        for line in lines:
            key, _, value = line.strip().partition(":")
            if line.startswith("Agent "):
                marketing = None
            elif key == "Marketing Name":
                marketing = value.strip()
            elif key == "Device Type" and value.strip() == "GPU" and marketing:
                names.append(marketing)
    return [name for name in names if name]


def hardware_reference(amd_environment, nvidia_environment, declared_pair=None):
    """Describe the compared hardware from the probes of both series.

    The two GPUs are a reference pair, not a claim of equivalent hardware. The
    operator declares which AMD and NVIDIA GPU the comparison is meant to be
    between; the declaration is confirmed only when those are the GPUs the two
    series recorded, so a result is never reported against hardware other than
    the hardware that produced it.
    """
    amd = recorded_gpus(amd_environment, "amd")
    nvidia = recorded_gpus(nvidia_environment, "nvidia")
    declared = list(declared_pair) if declared_pair else None
    confirmed = bool(
        declared and len(declared) == 2 and declared[0] in amd and nvidia == [declared[1]]
    )
    pair = (
        f"{declared[0]} vs {declared[1]}"
        if confirmed
        else f"{' / '.join(amd) or 'unrecorded AMD GPU'} vs "
        f"{' / '.join(nvidia) or 'unrecorded NVIDIA GPU'}"
    )
    if confirmed:
        standing = "declared reference pair"
    elif declared:
        standing = "declared reference pair does not match the recorded GPUs"
    else:
        standing = "reference pair not declared"
    return {
        "amd_gpus": amd,
        "nvidia_gpus": nvidia,
        "declared_pair": declared,
        "pair_confirmed": confirmed,
        "description": f"{pair}; {standing}",
    }


def collect_environment(root, runtime, model):
    root = Path(root).resolve()
    commands = []
    if runtime == "amd":
        commands = [
            ["/opt/rocm/bin/rocminfo"],
            ["/opt/rocm/bin/rocm-smi", "--showdriverversion"],
            ["/opt/rocm/bin/migraphx-driver", "--version"],
            ["pacman", "-Q", "rocm-hip-sdk", "migraphx"],
        ]
    else:
        commands = [
            ["nvidia-smi", "--query-gpu=name,driver_version", "--format=csv,noheader"],
            [
                "docker",
                "image",
                "inspect",
                "nvcr.io/nvidia/deepstream:9.1-triton-multiarch",
                "--format",
                "{{json .RepoDigests}}",
            ],
        ]
    return {
        "probes": [probe(command) for command in commands],
        "model_sha256": sha256(root / "assets" / model),
        "source_clip_sha256": sha256(root / "assets" / "sample_1080p_h264_x8.mp4"),
        "custom_parser_sha256": sha256(root / "assets" / "libnvdsinfer_custom_impl_Yolo.so"),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", required=True, choices=("amd", "nvidia"))
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--model")
    parser.add_argument("--find-engine", type=int, metavar="BATCH")
    args = parser.parse_args()
    path = args.root.resolve() / args.runtime / "manifest.json"
    if not path.is_file():
        path = args.root.resolve() / args.runtime / "e2e-manifest.json"
    manifest = json.loads(path.read_text())
    model = args.model or manifest["model"]
    if model != manifest["model"]:
        raise SystemExit("environment refresh model does not match manifest")
    if args.find_engine:
        print(compiled_engine(args.root.resolve(), model, args.find_engine))
        return
    current = collect_environment(args.root, args.runtime, model)
    for key, value in current.items():
        previous = manifest["environment"].get(key)
        if key.endswith("_sha256") and previous is not None and previous != value:
            raise SystemExit(f"environment refresh would replace recorded {key}")
        manifest["environment"][key] = value
    path.write_text(json.dumps(manifest, indent=2) + "\n")
    print(path)


if __name__ == "__main__":
    main()
