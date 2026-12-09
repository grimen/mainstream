#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import argparse
import json
import os
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--app-id", required=True)
    parser.add_argument("--build", type=Path, required=True)
    args = parser.parse_args()
    catalog = json.loads((ROOT / "tests/fixtures/sdk_apps/catalog.json").read_text())
    app = next((item for item in catalog["applications"] if item["id"] == args.app_id), None)
    if app is None or not app["tests"]:
        raise RuntimeError(f"{args.app_id} has no delegated functional acceptance test")
    expression = "^(" + "|".join(re.escape(test) for test in app["tests"]) + ")$"
    if args.app_id == "triton_backend_ensemble":
        (args.build.resolve() / "triton_ensemble-trace.json").unlink(missing_ok=True)
    env = dict(os.environ)
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_VA_RENDER_DEVICE"] = "128"
    env["TRITON_ENSEMBLE_ENABLE_GPU"] = "1"
    env["TRITON_YOLO_ENABLE_AMD"] = "1"
    env["LIDAR_INFERENCE_AMD_ACCEPTANCE"] = "1"
    if args.app_id in ("deepstream_image_meta_test", "deepstream_transfer_learning_app"):
        env.pop("HIP_VISIBLE_DEVICES", None)
    env["LD_LIBRARY_PATH"] = "/opt/rocm/lib" + (
        os.pathsep + env["LD_LIBRARY_PATH"] if env.get("LD_LIBRARY_PATH") else ""
    )
    command = [
        "ctest",
        "--test-dir",
        str(args.build.resolve()),
        "--verbose",
        "-j1",
        "-R",
        expression,
    ]
    print(f"SDK_APPS_COMMAND: {command}")
    result = subprocess.run(command, env=env, text=True, capture_output=True, timeout=1800)
    output = result.stdout + result.stderr
    print(output)
    if result.returncode != 0:
        raise RuntimeError(f"{app['name']} acceptance failed")
    if re.search(r"(?m)^SKIP(?::|\s)|\*\*\*Skipped|\*\*\*Not Run", output):
        raise RuntimeError(f"{app['name']}: SKIP is not PASS")
    for test in app["tests"]:
        if not re.search(rf"Test\s+#\d+: {re.escape(test)}\s+\.+", output):
            raise RuntimeError(f"{app['name']}: CTest did not select {test}")
    if app.get("output_pattern") and not re.search(app["output_pattern"], output):
        raise RuntimeError(f"{app['name']}: missing functional output {app['output_pattern']}")
    print(f"PASS: {app['name']}: {app['evidence']}")


if __name__ == "__main__":
    main()
