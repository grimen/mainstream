#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run the pinned occupancy app and verify Entry/Exit analytics over Kafka."""

import argparse
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import tempfile
import time
from pathlib import Path

TOPIC = "quickstart-events"


def replace_group(text, name, body):
    pattern = re.compile(rf"^\[{re.escape(name)}\]\n.*?(?=^\[|\Z)", re.MULTILINE | re.DOTALL)
    replacement = f"[{name}]\n{body.strip()}\n\n"
    if not pattern.search(text):
        raise RuntimeError(f"missing config group {name}")
    return pattern.sub(replacement, text, count=1)


def write_configs(work, source, clip, detector, msg2p):
    analytics = work / "nvdsanalytics_config.txt"
    msgconv = work / "msgconv_sample_config.txt"
    detector_config = work / "pgie_peoplenet_tao_config.txt"
    labels = work / "labels.txt"
    analytics.write_text(
        (source / "config/nvdsanalytics_config.txt")
        .read_text()
        .replace(
            "line-crossing-Exit=900;1000;850;900;300;1000;1350;800;",
            "line-crossing-Exit=789;672;1084;900;851;773;1203;732",
        )
        .replace("extended=0", "extended=1")
        .replace("mode=balanced", "mode=loose")
    )
    shutil.copyfile(source / "config/msgconv_sample_config.txt", msgconv)
    labels.write_text("Person\nBag\nFace\n")
    detector_config.write_text(f"""[property]
gpu-id=0
net-scale-factor=0.00392156862745098
labelfile-path={labels}
infer-dims=3;1080;1920
batch-size=1
process-mode=1
model-color-format=0
network-mode=2
num-detected-classes=3
cluster-mode=4
interval=0
gie-unique-id=1
custom-lib-path={detector}
parse-bbox-func-name=NvDsInferParseOccupancyPerson

[class-attrs-all]
pre-cluster-threshold=0.2
""")
    config = (source / "config/dstest_occupancy_analytics.txt").read_text()
    groups = {
        "tiled-display": "enable=0\nrows=1\ncolumns=1\nwidth=1280\nheight=720\ngpu-id=0",
        "source0": f"enable=1\ntype=3\nuri={clip.as_uri()}\nnum-sources=1\ngpu-id=0\nnvbuf-memory-type=0",
        "source1": "enable=0",
        "sink0": "enable=1\ntype=1\nsync=0",
        "sink1": f"""enable=1
type=6
msg-conv-config={msgconv}
msg-conv-msg2p-lib={msg2p}
msg-conv-payload-type=257
msg-broker-proto-lib=/opt/nvidia/deepstream/deepstream/lib/libnvds_kafka_proto.so
msg-broker-conn-str=localhost;9092;{TOPIC}
topic={TOPIC}
sync=0""",
        "sink2": "enable=0",
        "message-converter": "enable=0",
        "osd": "enable=0\ngpu-id=0",
        "streammux": """gpu-id=0
live-source=0
batch-size=1
batched-push-timeout=40000
width=1920
height=1080
enable-padding=0
nvbuf-memory-type=0""",
        "primary-gie": f"enable=1\ngpu-id=0\nbatch-size=1\nconfig-file={detector_config}\nnvbuf-memory-type=0",
        "tracker": "enable=1\ntracker-width=640\ntracker-height=384\ngpu-id=0\nenable-batch-process=0",
        "nvds-analytics": f"enable=1\nconfig-file={analytics}",
        "tests": "file-loop=0",
    }
    for name, body in groups.items():
        config = replace_group(config, name, body)
    path = work / "dstest_occupancy_analytics.txt"
    path.write_text(config)
    return path


def validate_messages(evidence):
    errors = []
    messages = evidence["messages"]
    if not messages:
        errors.append("no occupancy messages")
    if not any(message.get("entry", 0) > 0 for message in messages):
        errors.append("Entry cumulative count never increased")
    if not any(message.get("exit", 0) > 0 for message in messages):
        errors.append("Exit cumulative count never increased")
    if not any(message.get("occupancy") == 1 for message in messages) or not any(
        message.get("entry", 0) > 0 and message.get("exit", 0) > 0 and message.get("occupancy") == 0
        for message in messages
    ):
        errors.append("occupancy did not rise to one and return to zero")
    if any(message.get("source") != 0 for message in messages):
        errors.append("wrong source id")
    if (
        "Deleting pipeline" not in evidence["app_output"]
        and "App run successful" not in evidence["app_output"]
    ):
        errors.append("app did not tear down its pipeline")
    return errors


def port_open():
    with socket.socket() as sock:
        sock.settimeout(0.5)
        return sock.connect_ex(("127.0.0.1", 9092)) == 0


def stop_process(proc):
    if proc is None or proc.poll() is not None:
        return
    os.killpg(proc.pid, signal.SIGTERM)
    try:
        proc.wait(timeout=10)
    except subprocess.TimeoutExpired:
        os.killpg(proc.pid, signal.SIGKILL)
        proc.wait(timeout=5)


def run_kafka(home, work, env):
    if port_open():
        raise RuntimeError("localhost:9092 is already in use")
    properties = (home / "config/kraft/server.properties").read_text()
    properties = re.sub(
        r"^log.dirs=.*$", f"log.dirs={work / 'kraft-logs'}", properties, flags=re.MULTILINE
    )
    config = work / "server.properties"
    config.write_text(properties)
    cluster = subprocess.run(
        [str(home / "bin/kafka-storage.sh"), "random-uuid"],
        check=True,
        capture_output=True,
        text=True,
        env=env,
    ).stdout.strip()
    subprocess.run(
        [str(home / "bin/kafka-storage.sh"), "format", "-t", cluster, "-c", str(config)],
        check=True,
        capture_output=True,
        env=env,
        timeout=30,
    )
    log = (work / "kafka.log").open("w")
    proc = subprocess.Popen(
        [str(home / "bin/kafka-server-start.sh"), str(config)],
        stdout=log,
        stderr=subprocess.STDOUT,
        env=env,
        start_new_session=True,
    )
    for _ in range(60):
        if port_open():
            break
        if proc.poll() is not None:
            raise RuntimeError("Kafka exited during startup")
        time.sleep(1)
    else:
        raise RuntimeError("Kafka did not listen on localhost:9092")
    subprocess.run(
        [
            str(home / "bin/kafka-topics.sh"),
            "--create",
            "--topic",
            TOPIC,
            "--bootstrap-server",
            "localhost:9092",
            "--partitions",
            "1",
            "--replication-factor",
            "1",
        ],
        check=True,
        capture_output=True,
        env=env,
        timeout=30,
    )
    return proc, log


def main():
    parser = argparse.ArgumentParser()
    for name in ("app", "detector", "msg2p", "plugin_dir", "kafka_home"):
        parser.add_argument("--" + name.replace("_", "-"), type=Path, required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    source = (
        root
        / "examples/nvidia/deepstream_reference_apps/legacy_apps/deepstream-occupancy-analytics"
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
        raise RuntimeError(f"upstream occupancy app changed:\n{changed}")
    java_env = os.environ.copy()
    java_home = Path(os.environ.get("JAVA_HOME", Path.home() / ".local/share/jdk-17.0.20.1+1-jre"))
    if (java_home / "bin/java").is_file():
        java_env["JAVA_HOME"] = str(java_home)
        java_env["PATH"] = str(java_home / "bin") + os.pathsep + java_env.get("PATH", "")
    elif not shutil.which("java"):
        raise RuntimeError("Java is required for Kafka acceptance")

    kafka_proc = None
    kafka_log = None
    with tempfile.TemporaryDirectory(prefix="occupancy_analytics-occupancy-") as tmp:
        work = Path(tmp)
        try:
            kafka_proc, kafka_log = run_kafka(args.kafka_home.resolve(), work, java_env)
            clip = work / "occupancy.mp4"
            clean = dict(os.environ, GST_PLUGIN_PATH="")
            subprocess.run(
                [
                    "gst-launch-1.0",
                    "-q",
                    "videotestsrc",
                    "num-buffers=48",
                    "pattern=ball",
                    "!",
                    "video/x-raw,format=I420,width=1920,height=1080,framerate=10/1",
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
                timeout=60,
            )
            config = write_configs(
                work, source, clip, args.detector.resolve(), args.msg2p.resolve()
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
                    [str(args.app.resolve()), "-c", str(config)],
                    cwd=work,
                    env=env,
                    capture_output=True,
                    text=True,
                    timeout=90,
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
            messages = []
            for line in consumer.stdout.splitlines():
                try:
                    messages.append(json.loads(line))
                except json.JSONDecodeError:
                    pass
            evidence = {"messages": messages, "app_output": app_output}
            errors = validate_messages(evidence)
            if app.returncode:
                errors.insert(0, f"app exited {app.returncode}")
            print(
                f"OCCUPANCY_ANALYTICS_OCCUPANCY messages={len(messages)} app_exit={app.returncode}"
            )
            if errors:
                print(consumer.stdout[-4000:] + consumer.stderr[-2000:])
                raise AssertionError("; ".join(errors))
            print("PASS: Entry and Exit counts, occupancy 1-to-0 transition, real Kafka payloads")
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
