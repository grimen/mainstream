#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run NVIDIA's unmodified Python analytics samples against generated inputs.

The shipped analytics geometry defines the oracle: stream 0 has a vehicle
crossing Exit and objects in ROI RF. Both APIs must report those fields and
must agree on their observed maxima.
"""

import argparse
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path


def check_factory(name, env):
    return (
        subprocess.run(
            ["gst-inspect-1.0", name], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
        ).returncode
        == 0
    )


def parse_output(text):
    patterns = {
        "roi": r"object in ROI count: .*?'RF': (\d+)",
        "lc_current": r"object line crossing current count: .*?'Exit': (\d+)",
        "lc_cumulative": r"object line crossing cumulative count: .*?'Exit': (\d+)",
        "objects": r"object count: .*?[\'\"]?0[\'\"]?: (\d+)",
    }
    values = {key: [int(v) for v in re.findall(pattern, text)] for key, pattern in patterns.items()}
    for key in ("roi", "lc_current", "lc_cumulative", "objects"):
        if not values[key] or max(values[key]) < 1:
            raise AssertionError(f"{key} count missing: {values[key]}")
    frames = re.findall(r"Frame \d+ object count:", text)
    if len(frames) < 40:
        raise AssertionError(f"only {len(frames)} frame metadata lines")
    if "ROI status: ['RF']" not in text:
        raise AssertionError("per-object ROI RF status missing")
    if "line crossing status: ['Exit']" not in text:
        raise AssertionError("per-object Exit crossing status missing")
    if "overcrowding status: {'OC': 1}" not in text or "overcrowding status: {'OC': 0}" not in text:
        raise AssertionError("overcrowding status did not transition true to false")
    if "moving in direction:" not in text:
        raise AssertionError("per-object direction status missing")
    return {key: max(counts) for key, counts in values.items()}


def main():
    p = argparse.ArgumentParser()
    for name in ("api", "app_root", "config_dir", "parser", "plugin_dir", "bindings"):
        p.add_argument("--" + name.replace("_", "-"), required=True)
    args = p.parse_args()
    for exe in ("gst-launch-1.0", "gst-inspect-1.0"):
        if not shutil.which(exe):
            print(f"SKIP: {exe} unavailable")
            return
    clean = dict(os.environ, GST_PLUGIN_PATH="")
    for factory in ("videotestsrc", "x264enc", "h264parse", "mp4mux", "uridecodebin"):
        if not check_factory(factory, clean):
            print(f"SKIP: optional {factory} unavailable")
            return
    env = dict(os.environ, GST_PLUGIN_PATH=args.plugin_dir)
    for factory in (
        "nvstreammux",
        "nvinfer",
        "nvtracker",
        "nvdsanalytics",
        "nvmultistreamtiler",
        "nvdsosd",
        "nveglglessink",
    ):
        if not check_factory(factory, env):
            raise AssertionError(f"mainstream {factory} unavailable")
    with tempfile.TemporaryDirectory(prefix="pyservicemaker-analytics-") as tmp:
        work = Path(tmp)
        for i in range(2):
            clip = work / f"stream{i}.mp4"
            subprocess.run(
                [
                    "gst-launch-1.0",
                    "-q",
                    "videotestsrc",
                    "num-buffers=24",
                    "pattern=ball",
                    "!",
                    "video/x-raw,format=I420,width=640,height=360,framerate=10/1",
                    "!",
                    "x264enc",
                    "tune=zerolatency",
                    "speed-preset=ultrafast",
                    "bframes=0",
                    "key-int-max=12",
                    "!",
                    "h264parse",
                    "!",
                    "mp4mux",
                    "!",
                    "filesink",
                    f"location={clip}",
                ],
                env=clean,
                check=True,
                capture_output=True,
                text=True,
                timeout=45,
            )
        shutil.copyfile(
            Path(args.config_dir) / "config_nvdsanalytics.txt", work / "config_nvdsanalytics.txt"
        )
        (work / "labels.txt").write_text("Car\nBicycle\nPerson\nRoadsign\n")
        (work / "nvdsanalytics_pgie_config.txt").write_text(f"""[property]
gpu-id=0
net-scale-factor=0.00392156862745098
infer-dims=3;1080;1920
labelfile-path=labels.txt
batch-size=2
process-mode=1
model-color-format=0
network-mode=2
num-detected-classes=4
interval=0
gie-unique-id=1
cluster-mode=2
custom-lib-path={args.parser}
parse-bbox-func-name=NvDsInferParseAnalyticsHostBoxes

[class-attrs-all]
pre-cluster-threshold=0.2
topk=20
nms-iou-threshold=0.5
""")
        env.update(
            PYTHONPATH=args.bindings,
            MAINSTREAM_SAMPLE_CONFIG_DIR=str(work),
            MAINSTREAM_TRACKER_LIB="builtin",
            GST_REGISTRY=str(work / "registry.bin"),
        )
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        uris = [(work / f"stream{i}.mp4").as_uri() for i in range(2)]
        results = {}
        for api in (args.api, "pipeline" if args.api == "flow" else "flow"):
            script = (
                Path(args.app_root)
                / f"{api}_api/deepstream_nvdsanalytics_test_app/deepstream_nvdsanalytics.py"
            )
            proc = subprocess.run(
                ["python3", str(script), *uris],
                cwd=work,
                env=env,
                capture_output=True,
                text=True,
                timeout=120,
            )
            frames = proc.stdout.count(" object count: ")
            print(f"{api}: status={proc.returncode}, frame lines={frames}", flush=True)
            if proc.returncode or "Traceback" in proc.stderr:
                print(proc.stdout[-3000:] + proc.stderr[-3000:], flush=True)
            if proc.returncode or "Traceback" in proc.stderr or "ERROR from element" in proc.stderr:
                raise AssertionError(f"{api} sample failed")
            try:
                results[api] = parse_output(proc.stdout)
            except AssertionError:
                print(proc.stdout[-8000:] + proc.stderr[-2000:], flush=True)
                raise
        if results["flow"] != results["pipeline"]:
            raise AssertionError(f"API analytics counts disagree: {results}")
        print(f"analytics sample parity: {results}")


if __name__ == "__main__":
    main()
