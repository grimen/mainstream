#!/usr/bin/env python3
"""AMD acceptance for the unmodified can-orientation sample.

Launches the sample on the committed 64x64 GREY fixture. There is no skip
path and no shipped NVIDIA archive. A missing plugin, the wrong GPU, a
non-finite angle, or a yaw mismatch fails the process.
"""

import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

from check_capture import check


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def replace_once(text, old, new):
    if old not in text:
        raise AssertionError(f"config is missing {old!r}")
    return text.replace(old, new, 1)


def main(binary, customlib, root, plugin_dir):
    binary, customlib, root, plugin_dir = Path(binary), Path(customlib), Path(root), Path(plugin_dir)
    if binary.name.endswith("-cpu-stub"):
        raise AssertionError("compile-only CUDA stub cannot satisfy AMD acceptance")
    manifest_path = root / "tests/fixtures/can_orientation/manifest.json"
    manifest = json.loads(manifest_path.read_text())
    raw = root / "tests/fixtures/can_orientation/can_axes.grey"
    if sha256(raw) != manifest["raw_sha256"]:
        raise AssertionError("committed can_axes.grey SHA-256 does not match the predeclared hash")
    for name in ("gstnvdsvideotemplate.so", "gstnvvideoconvert.so", "gstnvmultistream.so"):
        if not (plugin_dir / name).is_file():
            raise AssertionError(f"required plugin absent: {plugin_dir / name}")
    if not customlib.is_file():
        raise AssertionError("open replacement custom library absent")
    source = root / "src/apps/sample_apps/deepstream-can-orientation-app"
    width = int(manifest["width"])
    height = int(manifest["height"])
    with tempfile.TemporaryDirectory(prefix="can_orientation-") as temp:
        work = Path(temp)
        config = (source / "ds_can_orientation_raw.yaml").read_text()
        config = replace_once(config, "width: 870", f"width: {width}")
        config = replace_once(config, "height: 1200", f"height: {height}")
        config = replace_once(
            config,
            "/opt/nvidia/deepstream/deepstream/lib/libnvds_vpicanmatch.so",
            str(customlib),
        )
        config = replace_once(config, "egl_display: true", "egl_display: false")
        config = replace_once(config, "sync: true", "sync: false")
        config_path = work / "can.yaml"
        config_path.write_text(config)
        capture = work / "capture.jsonl"
        env = os.environ.copy()
        env["CAN_ORIENTATION_CAPTURE"] = str(capture)
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["GST_PLUGIN_PATH"] = str(plugin_dir)
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        env.pop("MAINSTREAM_CPU_NVMM_ALIAS", None)
        run = subprocess.run(
            [str(binary), "-c", str(config_path), "-r", str(raw)],
            cwd=work,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            timeout=540,
        )
        stdout = work / "stdout.txt"
        stdout.write_text(run.stdout)
        sys.stdout.write(run.stdout)
        if not run.stdout.endswith("\n"):
            sys.stdout.write("\n")
        if run.returncode:
            raise AssertionError(f"sample exited {run.returncode}")
        device = re.search(r"CAN_ORIENTATION_DEVICE: name=(.*) integrated=(\d+) id=(\d+)", run.stdout)
        if not device:
            raise AssertionError("sample did not report CAN_ORIENTATION_DEVICE")
        name, integrated, dev_id = device.group(1), int(device.group(2)), int(device.group(3))
        if "7900" not in name or integrated != 0 or dev_id != 0:
            raise AssertionError(
                f"sample did not run on the discrete 7900 XT: name={name} integrated={integrated} id={dev_id}"
            )
        if "780M" in name or "gfx1103" in name:
            raise AssertionError(f"sample selected the display GPU: {name}")
        check(manifest, capture, stdout)
        for line in capture.read_text().splitlines():
            print(line)
        print("PASS: committed GREY frames, orientation, yaw display, and EOS on the 7900 XT")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 5:
        raise SystemExit("usage: run_acceptance.py BINARY CUSTOMLIB ROOT PLUGIN_DIR")
    sys.exit(main(sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]))
