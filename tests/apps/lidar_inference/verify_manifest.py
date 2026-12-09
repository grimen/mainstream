#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""CPU-only check of the packet's open-source contract inputs."""

from __future__ import annotations

import hashlib
import json
import re
import sys
from pathlib import Path


def main() -> int:
    repo = Path(sys.argv[1])
    item = json.loads((repo / "tests/fixtures/lidar_inference/manifest.json").read_text())
    source = item["source"]
    appdir = repo / "src/apps/sample_apps/deepstream-lidar-inference-app"
    files = {
        "app_sha256": appdir / "deepstream_lidar_infer_main.cpp",
        "config_sha256": appdir / "configs/config_lidar_triton_infer.yaml",
        "list_sha256": appdir / "configs/lidar_data_list.yaml",
    }
    for key, path in files.items():
        assert hashlib.sha256(path.read_bytes()).hexdigest() == source[key], path
    entries = re.findall(r"^\s*-\s*\d+:\s*(\S+\.bin)\s*$", files["list_sha256"].read_text(), re.M)
    assert [Path(p).name for p in entries] == source["point_cloud_files"], entries
    assert len(entries) == source["frame_count"] == 2
    config = files["config_sha256"].read_text()
    assert "file_loop: False" in config and "points_num: 204800" in config
    assert "type: ds3d::datafilter" in config
    assert "libnvds_lidarfilewrite.so" in config
    assert item["model"]["input_points_shape"] == [1, 204800, 4]
    pins = item["acceptance_sha256"]
    assert set(pins) == {"config", "data_list", "102.bin", "103.bin", "pointpillars.onnx"}
    for name, value in pins.items():
        assert isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value), name
    print("Lidar inference source manifest passed; acceptance pins are recorded")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
