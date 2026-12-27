#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run the pinned retail app and verify tracked basket payloads over Kafka."""

import argparse
import importlib.util
import json
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

spec = importlib.util.spec_from_file_location(
    "occupancy_analytics_acceptance",
    Path(__file__).resolve().parents[1] / "occupancy_analytics/run_acceptance.py",
)
kafka_helper = importlib.util.module_from_spec(spec)
spec.loader.exec_module(kafka_helper)
run_kafka = kafka_helper.run_kafka
stop_process = kafka_helper.stop_process


TOPIC = "detections"


def set_key(text, key, value):
    pattern = re.compile(rf"^(\s*){re.escape(key)}\s*[:=].*$", re.MULTILINE)
    if pattern.search(text):
        return pattern.sub(lambda match: f"{match.group(1)}{key}={value}", text, count=1)
    if "[property]" in text:
        return text.replace("[property]", f"[property]\n{key}={value}", 1)
    return re.sub(
        r"^property:\s*$", f"property:\n  {key}={value}", text, count=1, flags=re.MULTILINE
    )


def drop_keys(text, keys):
    for key in keys:
        text = re.sub(rf"^\s*{re.escape(key)}\s*[:=].*\n", "", text, flags=re.MULTILINE)
    return text


def write_configs(work, source, clip, parser, msgconv):
    configs = work / "configs"
    shutil.copytree(source / "configs", configs)
    app_config = configs / "retail_iva.yml"
    app_config.write_text(
        re.sub(
            r"^  location: .*$",
            f"  location: {clip}",
            app_config.read_text(),
            count=1,
            flags=re.MULTILINE,
        )
        .replace("msg2p-lib: ../nvmsgconv/libnvds_msgconv.so", f"msg2p-lib: {msgconv}")
        .replace("frame-interval: 30", "frame-interval: 1")
    )
    primary = configs / "pgie_config_peoplenet.yml"
    (configs / "labels.txt").write_text("Person\nBag\nFace\n")
    primary.write_text(f"""property:
  gpu-id: 0
  net-scale-factor: 0.0039215697906911373
  infer-dims: "3;1080;1920"
  labelfile-path: {configs / "labels.txt"}
  batch-size: 1
  process-mode: 1
  model-color-format: 0
  network-mode: 2
  num-detected-classes: 3
  interval: 0
  gie-unique-id: 1
  cluster-mode: 4
  filter-out-class-ids: "1;2"
  custom-lib-path: {parser}
  parse-bbox-func-name: NvDsInferParseRetailPerson

class-attrs-all:
  topk: 20
  nms-iou-threshold: 0.5
  pre-cluster-threshold: 0.3
  detected-min-w: 20
  detected-min-h: 20
""")

    secondary = configs / "basket_classifier.yml"
    secondary.write_text(f"""property:
  gpu-id: 0
  net-scale-factor: 1.0
  offsets: "103.939;116.779;123.68"
  model-color-format: 1
  labelfile-path: {configs / "labels.txt"}
  infer-dims: "3;224;224"
  batch-size: 1
  classifier-type: hasBasketClassifier
  network-mode: 2
  process-mode: 2
  interval: 0
  network-type: 1
  gie-unique-id: 2
  classifier-threshold: 0.5
  custom-lib-path: {parser}
  parse-classifier-func-name: NvDsInferParseBasketClassifier
""")
    tracker = configs / "dstest4_tracker_config.txt"
    tracker.write_text(drop_keys(tracker.read_text(), ("ll-lib-file", "ll-config-file")))
    return app_config


def decode_payloads(text):
    decoder = json.JSONDecoder()
    messages = []
    offset = 0
    while offset < len(text):
        while offset < len(text) and text[offset].isspace():
            offset += 1
        try:
            message, offset = decoder.raw_decode(text, offset)
        except json.JSONDecodeError:
            offset += 1
            continue
        messages.append(message)
    return messages


def validate_retail(evidence):
    errors = []
    messages = evidence["messages"]
    if len(messages) < 2:
        errors.append("fewer than two retail payloads")
    ids = {message.get("object", {}).get("id") for message in messages}
    if not ids or ids == {"0"} or "0" in ids:
        errors.append("person is not persistently tracked")
    if len(ids) != 1:
        errors.append(f"person tracking id changed: {sorted(ids)}")
    for index, message in enumerate(messages):
        obj = message.get("object", {})
        if obj.get("obj_prop", {}).get("hasBasket") != "hasBasket":
            errors.append(f"payload {index} lacks hasBasket classification")
        if message.get("event_des", {}).get("type") != "entry":
            errors.append(f"payload {index} is not a person entry")
        bbox = obj.get("bbox", {})
        if not all(
            isinstance(bbox.get(key), (int, float))
            for key in ("topleftx", "toplefty", "bottomrightx", "bottomrighty")
        ):
            errors.append(f"payload {index} has no finite bbox")
    if evidence["app_output"].count("Person Count = 1") < 3:
        errors.append("fewer than three person metadata frames")
    if "Deleting pipeline" not in evidence["app_output"]:
        errors.append("app did not delete its pipeline")
    return errors


def main():
    parser = argparse.ArgumentParser()
    for name in ("app", "parser", "msgconv", "plugin_dir", "kafka_home"):
        parser.add_argument("--" + name.replace("_", "-"), type=Path, required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    source = (
        root / "examples/nvidia/deepstream_reference_apps/legacy_apps/deepstream-retail-analytics"
    )
    upstream = source.parents[1]
    changed = subprocess.run(
        [
            "git",
            "-C",
            str(upstream),
            "status",
            "--porcelain",
            "--",
            str(source.relative_to(upstream)),
        ],
        check=True,
        capture_output=True,
        text=True,
    ).stdout
    if changed:
        raise RuntimeError(f"upstream retail app changed:\n{changed}")
    if (
        not shutil.which("java")
        and not (Path.home() / ".local/share/jdk-17.0.20.1+1-jre/bin/java").is_file()
    ):
        raise RuntimeError("Java is required for Kafka acceptance")
    java_env = os.environ.copy()
    java_home = Path(os.environ.get("JAVA_HOME", Path.home() / ".local/share/jdk-17.0.20.1+1-jre"))
    if (java_home / "bin/java").is_file():
        java_env["JAVA_HOME"] = str(java_home)
        java_env["PATH"] = str(java_home / "bin") + os.pathsep + java_env.get("PATH", "")

    kafka_proc = None
    kafka_log = None
    with tempfile.TemporaryDirectory(prefix="retail_basket-retail-") as tmp:
        work = Path(tmp)
        try:
            kafka_proc, kafka_log = run_kafka(args.kafka_home.resolve(), work, java_env)
            clip = work / "retail.h264"
            subprocess.run(
                [
                    "ffmpeg",
                    "-v",
                    "error",
                    "-y",
                    "-f",
                    "lavfi",
                    "-i",
                    "testsrc2=size=1920x1080:rate=10",
                    "-frames:v",
                    "48",
                    "-c:v",
                    "libx264",
                    "-preset",
                    "ultrafast",
                    "-tune",
                    "zerolatency",
                    "-pix_fmt",
                    "yuv420p",
                    "-bsf:v",
                    "h264_mp4toannexb",
                    str(clip),
                ],
                check=True,
                capture_output=True,
                timeout=60,
            )
            config = write_configs(
                work, source, clip, args.parser.resolve(), args.msgconv.resolve()
            )
            env = dict(
                os.environ,
                GST_PLUGIN_PATH=str(args.plugin_dir.resolve()),
                GST_REGISTRY=str(work / "registry.bin"),
                HIP_VISIBLE_DEVICES="0",
                MAINSTREAM_VA_RENDER_DEVICE="128",
                LD_LIBRARY_PATH="/opt/rocm/lib",
            )
            env.pop("DISPLAY", None)
            env.pop("WAYLAND_DISPLAY", None)
            env.pop("LD_PRELOAD", None)
            try:
                app = subprocess.run(
                    [str(args.app.resolve()), str(config), "--no-display"],
                    cwd=work,
                    env=env,
                    capture_output=True,
                    text=True,
                    timeout=120,
                    check=False,
                )
                app_output = app.stdout + app.stderr
            except subprocess.TimeoutExpired as exc:
                print((exc.stdout or "") + (exc.stderr or ""))
                raise
            print(app_output)
            consumer = subprocess.run(
                [
                    str(args.kafka_home / "bin/kafka-console-consumer.sh"),
                    "--topic",
                    TOPIC,
                    "--from-beginning",
                    "--bootstrap-server",
                    "localhost:9092",
                    "--timeout-ms",
                    "10000",
                ],
                env=java_env,
                capture_output=True,
                text=True,
                timeout=30,
                check=False,
            )
            messages = decode_payloads(consumer.stdout)
            evidence = {"messages": messages, "app_output": app_output}
            errors = validate_retail(evidence)
            if app.returncode:
                errors.insert(0, f"app exited {app.returncode}")
            print(f"RETAIL_BASKET_RETAIL messages={len(messages)} app_exit={app.returncode}")
            if errors:
                print(consumer.stdout[-5000:] + consumer.stderr[-2000:])
                raise AssertionError("; ".join(errors))
            print("PASS: persistent tracked person, hasBasket classifier, real Kafka payloads")
        except Exception:
            if (work / "kafka.log").exists():
                print((work / "kafka.log").read_text()[-5000:])
            raise
        finally:
            stop_process(kafka_proc)
            if kafka_log is not None:
                kafka_log.close()


if __name__ == "__main__":
    main()
