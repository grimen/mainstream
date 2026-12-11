#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Contract checks for unmodified upstream C++ Service Maker apps."""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

import yaml

APP_DIRS = {
    "test1": ("deepstream_test1_app", "deepstream-test1-app"),
    "test2": ("deepstream_test2_app", "deepstream-test2-app"),
    "test3": ("deepstream_test3_app", "deepstream-test3-app"),
    "test4": ("deepstream_test4_app", "deepstream-test4-app"),
    "test5": ("deepstream_test5_app", "deepstream-test5-app"),
    "test5_dynamic": ("deepstream_test5_app", "deepstream-test5-app"),
    "appsrc": ("deepstream_appsrc_test_app", "deepstream-appsrc-test"),
    "appsrc_gpu": ("deepstream_appsrc_test_app", "deepstream-appsrc-test"),
    "sr": ("deepstream_sr_test_app", "deepstream-sr-test-app"),
}


def checked(
    command: list[str],
    *,
    env: dict[str, str] | None = None,
    cwd: Path | None = None,
    timeout: int = 120,
) -> str:
    result = subprocess.run(
        command, env=env, cwd=cwd, text=True, capture_output=True, timeout=timeout, check=False
    )
    output = result.stdout + result.stderr
    if result.returncode:
        raise AssertionError(f"{command[0]} exited {result.returncode}:\n{output}")
    return output


def media(tmp: Path, frames: int = 120) -> tuple[Path, Path, Path]:
    raw = tmp / "generated.i420"
    h264 = tmp / "generated.h264"
    mp4 = tmp / "generated.mp4"
    for target, tail in (
        (raw, ["filesink", f"location={raw}"]),
        (
            h264,
            [
                "x264enc",
                "tune=zerolatency",
                "byte-stream=true",
                "bframes=0",
                "key-int-max=15",
                "!",
                "video/x-h264,stream-format=byte-stream",
                "!",
                "filesink",
                f"location={h264}",
            ],
        ),
        (
            mp4,
            [
                "x264enc",
                "tune=zerolatency",
                "key-int-max=15",
                "!",
                "h264parse",
                "!",
                "mp4mux",
                "!",
                "filesink",
                f"location={mp4}",
            ],
        ),
    ):
        checked(
            [
                "gst-launch-1.0",
                "-q",
                "-e",
                "videotestsrc",
                f"num-buffers={frames}",
                "!",
                "video/x-raw,format=I420,width=160,height=120,framerate=30/1",
                "!",
                *tail,
            ]
        )
        assert target.stat().st_size > 1024, f"empty generated fixture: {target}"
    return raw, h264, mp4


def infer_config(tmp: Path, parser: Path) -> Path:
    config = tmp / "fixed-boxes.txt"
    config.write_text(
        "[property]\ngpu-id=0\nbatch-size=1\nnetwork-type=0\n"
        "process-mode=1\ninfer-dims=3;720;1280\n"
        "num-detected-classes=4\ngie-unique-id=1\ninterval=0\n"
        "cluster-mode=2\n"
        f"custom-lib-path={parser}\n"
        "parse-bbox-func-name=NvDsInferParseTest3FixedBoxes\n"
        "[class-attrs-all]\npre-cluster-threshold=0.2\n"
    )
    return config


def app_yaml(
    sample_dir: Path, app: str, tmp: Path, h264: Path, mp4: Path, infer: Path, broker: Path
) -> Path:
    names = {
        "test1": "dstest1_config_x86.yaml",
        "test2": "dstest2_config_x86.yaml",
        "test3": "dstest3_config_x86.yaml",
        "test4": "dstest4_config_x86.yaml",
        "test5": "test5_b2_x86.yaml",
        "test5_dynamic": "test5_b2_x86.yaml",
    }
    graph = yaml.safe_load((sample_dir / names[app]).read_text())
    for node in graph["deepstream"]["nodes"]:
        props = node.get("properties") or {}
        kind = node["type"]
        if "location" in props:
            props["location"] = str(h264)
        if "uri" in props:
            props["uri"] = mp4.as_uri()
        if "config-file-path" in props:
            props["config-file-path"] = str(infer)
        if kind == "nvinfer":
            props.pop("model-engine-file", None)
            props["batch-size"] = 1 if app != "test3" else 4
        if kind == "nvtracker":
            props.pop("ll-lib-file", None)
            props.pop("ll-config-file", None)
        if kind == "nvmsgconv":
            props.pop("config", None)
            props["msg2p-newapi"] = app == "test4"
            props["payload-type"] = 0 if app == "test4" else 1
            if app in {"test5", "test5_dynamic"}:
                props["multiple-payloads"] = True
            props["frame-interval"] = 1
        if kind == "nvmsgbroker":
            props.pop("config", None)
            props.pop("proto-lib", None)
            props["conn-str"] = f"file:{broker}"
            props["dummy"] = False
        if kind == "nveglglessink":
            props["sync"] = False
        node["properties"] = props
    fixture = tmp / "graph.yaml"
    fixture.write_text(yaml.safe_dump(graph))
    return fixture


def assert_counts(output: str, app: str) -> None:
    counts = [
        (int(vehicle), int(person))
        for vehicle, person in re.findall(
            r"Vehicle Count\s*=\s*(\d+).*Person Count\s*=\s*(\d+)", output
        )
    ]
    assert counts, f"{app}: no frame probe or appsink object counts:\n{output}"
    assert any(vehicle > 0 and person > 0 for vehicle, person in counts), (
        f"{app}: fixed parser objects did not reach the output:\n{output}"
    )


def assert_broker(broker: Path, app: str) -> None:
    records = []
    for path in broker.iterdir():
        if path.is_file():
            content = path.read_text()
            decoder = json.JSONDecoder()
            offset = 0
            while offset < len(content):
                offset += len(content[offset:]) - len(content[offset:].lstrip())
                if offset == len(content):
                    break
                record, consumed = decoder.raw_decode(content[offset:])
                records.append(record)
                offset += consumed
    classes = set()
    for record in records:
        if app in {"test5", "test5_dynamic"}:
            box = record.get("bbox", {})
            if (
                box.get("width", 0) > 0
                and box.get("height", 0) > 0
                and record.get("confidence", 0) > 0
            ):
                classes.add(record.get("classId"))
        else:
            obj = record.get("object", {})
            box = obj.get("bbox", {})
            if box.get("bottomrightx", 0) <= box.get("topleftx", 0) or box.get(
                "bottomrighty", 0
            ) <= box.get("toplefty", 0):
                continue
            for class_id in ("0", "2"):
                if obj.get(class_id, {}).get("confidence", 0) > 0:
                    classes.add(class_id)
    required = {0, 2} if app in {"test5", "test5_dynamic"} else {"0", "2"}
    assert required <= classes, f"{app}: inferred objects missing from broker: {records[:4]}"


def assert_recording(tmp: Path) -> None:
    recordings = list(tmp.glob("Smart_Record*.mp4"))
    assert recordings, "smart record emitted no MP4"
    playable = False
    for recording in recordings:
        if recording.stat().st_size <= 1024:
            continue
        result = subprocess.run(
            [
                "gst-launch-1.0",
                "-q",
                "filesrc",
                f"location={recording}",
                "!",
                "qtdemux",
                "!",
                "h264parse",
                "!",
                "fakesink",
            ],
            capture_output=True,
            text=True,
            timeout=20,
            check=False,
        )
        if result.returncode:
            continue
        if shutil.which("gst-discoverer-1.0"):
            discovered = subprocess.run(
                ["gst-discoverer-1.0", recording.as_uri()],
                capture_output=True,
                text=True,
                timeout=20,
                check=False,
            )
            playable |= discovered.returncode == 0 and "Duration:" in discovered.stdout
        else:
            playable = True
    assert playable, "smart record MP4 is empty or cannot be discovered and demuxed"


def main() -> None:
    cli = argparse.ArgumentParser()
    cli.add_argument("app", choices=APP_DIRS)
    cli.add_argument("--repo", required=True, type=Path)
    cli.add_argument("--build", required=True, type=Path)
    args = cli.parse_args()
    if args.app == "appsrc_gpu" and not Path("/dev/dri/renderD128").exists():
        print("SKIP: AMD render device unavailable for appsrc GPU memory contract")
        return
    repo = args.repo.resolve()
    build = args.build.resolve()
    install = build / "service-maker-install"
    checked(
        ["cmake", "--install", str(build), "--component", "service-maker", "--prefix", str(install)]
    )
    library = install / "lib/libnvds_service_maker.so"
    utils = install / "lib/libnvds_service_maker_utils.a"
    parser = build / "tests/apps/test3_multiuri/libtest3_fixed_bbox_parser.so"
    assert library.is_file(), f"native C++ Service Maker install missing: {library}"
    assert utils.is_file(), f"native C++ Service Maker utils missing: {utils}"
    assert parser.is_file(), f"fixed-box parser missing: {parser}"
    sample_name, executable_name = APP_DIRS[args.app]
    sample_dir = repo / "src/service-maker/sources/apps/cpp" / sample_name
    with tempfile.TemporaryDirectory(prefix=f"mainstream-sm-{args.app}-") as work:
        tmp = Path(work)
        app_build = tmp / "build"
        checked(
            [
                "cmake",
                "-G",
                "Ninja",
                "-S",
                str(sample_dir),
                "-B",
                str(app_build),
                f"-Dnvds_service_maker_DIR={install / 'src/service-maker/cmake'}",
                f"-Dnvds_service_maker_INCLUDE_DIR={install / 'src/service-maker'}",
                f"-Dnvds_service_maker_LIBRARY={library}",
                f"-Dnvds_plugin_LIBRARY={utils}",
            ]
        )
        checked(["cmake", "--build", str(app_build)])
        executable = app_build / executable_name
        # test3 decodes the clip on four sources into a 1920x1080 batch of
        # four, so it uses a quarter of the frames: the same 120 frames per
        # run as the single-source samples. With 120 per source the CPU-only
        # scaling path (no AMD device, Debug coverage build) needs about 140 s
        # and passes only beyond the 120 s budget below.
        raw, h264, mp4 = media(tmp, 30 if args.app == "test3" else 120)
        config = infer_config(tmp, parser)
        broker = tmp / "broker"
        broker.mkdir()
        env = os.environ.copy()
        env["GST_PLUGIN_PATH"] = str(build / "gst-plugins")
        env["LD_LIBRARY_PATH"] = str(install / "lib") + os.pathsep + env.get("LD_LIBRARY_PATH", "")
        env["MAINSTREAM_SM_INFER_CONFIG"] = str(config)
        hardware = Path("/dev/dri/renderD128").exists()
        if hardware:
            env["MAINSTREAM_VA_RENDER_DEVICE"] = "128"
            env["GST_DEBUG"] = "nvv4l2decoder:4,nvinfer:2"
            env["GST_DEBUG_NO_COLOR"] = "1"
        else:
            # No AMD device: nvvideoconvert's device output needs the opt-in
            # host-backed NVMM alias, as every CPU-CI sample run sets it.
            env["MAINSTREAM_CPU_NVMM_ALIAS"] = "1"
        if args.app.startswith("test"):
            fixture = app_yaml(sample_dir, args.app, tmp, h264, mp4, config, broker)
            command = [str(executable), str(fixture)]
            if args.app in {"test5", "test5_dynamic"}:
                source_name = (
                    "source_list_dynamic.yaml"
                    if args.app == "test5_dynamic"
                    else "source_list_static.yaml"
                )
                source = yaml.safe_load((sample_dir / source_name).read_text())
                source["source-list"] = [
                    {"uri": mp4.as_uri(), "sensor-id": "sensor0", "sensor-name": "generated"}
                ]
                source["source-config"]["properties"]["file-loop"] = False
                source_path = tmp / "sources.yaml"
                source_path.write_text(yaml.safe_dump(source))
                command = [str(executable), "-c", str(fixture), "-s", str(source_path)]
        elif args.app in {"appsrc", "appsrc_gpu"}:
            command = [str(executable), str(raw), "160", "120", "24", "I420"]
            if args.app == "appsrc_gpu":
                command.append("gpu")
        else:
            command = [str(executable), mp4.as_uri()]
        output = checked(command, env=env, cwd=tmp, timeout=120)
        if hardware:
            if args.app in {"appsrc", "appsrc_gpu"}:
                assert "nvinfer read CUDA_DEVICE NvBufSurface" in output, (
                    "appsrc path never reached a device-backed surface"
                )
            else:
                assert "selected decoder backend vah264dec" in output, (
                    f"{args.app}: AMD VA decoder was not selected:\n{output}"
                )
        if args.app in {"test1", "test2", "test3", "appsrc", "appsrc_gpu"}:
            assert_counts(output, args.app)
        elif args.app in {"test4", "test5", "test5_dynamic"}:
            assert_broker(broker, args.app)
        else:
            assert_recording(tmp)
        print(f"{args.app}: upstream CMake build, EOS, and output contract passed")


if __name__ == "__main__":
    main()
