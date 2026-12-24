#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import argparse
import base64
import ctypes
import hashlib
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import sysconfig
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

from output_oracle import dimensions_available, load_frames, validate_result

ROOT = Path(__file__).resolve().parents[3]
SAVANT = ROOT / "examples/savant"
DIRECT_SOURCE_KINDS = {
    "external",
    "bypass_model",
    "conditional",
    "face_reid",
    "scene_change",
    "telemetry",
}


def stop_process(process):
    if process is None or process.poll() is not None:
        return
    try:
        os.killpg(process.pid, signal.SIGTERM)
        process.wait(timeout=15)
    except (ProcessLookupError, subprocess.TimeoutExpired):
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait(timeout=10)


def wait_process(process, name, timeout):
    try:
        return process.wait(timeout=timeout)
    except subprocess.TimeoutExpired as error:
        raise AssertionError(f"{name} exceeded {timeout} seconds") from error


def environment(work, build):
    env = dict(os.environ)
    env["PATH"] = os.pathsep.join(
        [str(Path.home() / ".local/bin"), "/opt/rocm/bin", env.get("PATH", "")]
    )
    env.pop("LD_PRELOAD", None)
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    env["PROJECT_PATH"] = str(SAVANT)
    env["PYTHONPATH"] = os.pathsep.join(
        [
            sysconfig.get_path("purelib"),
            str(ROOT / "src/bindings"),
            str(build / "savant"),
            str(SAVANT),
            str(SAVANT / "gst_plugins/python"),
            str(SAVANT / "adapters/gst/gst_plugins/python"),
            str(SAVANT / "adapters/ds/gst_plugins/python"),
            env.get("PYTHONPATH", ""),
        ]
    )
    savant_rs = subprocess.run(
        [sys.executable, "-c", "import savant_rs; print(savant_rs.__path__[0])"],
        check=True,
        capture_output=True,
        text=True,
        env={"PYTHONPATH": sysconfig.get_path("purelib")},
    ).stdout.strip()
    env["LD_LIBRARY_PATH"] = os.pathsep.join(
        [
            str(build / "libs"),
            str(build / "savant"),
            str(Path(savant_rs).parent / "savant_rs.libs"),
            str(Path.home() / ".local/lib/crun"),
            "/opt/rocm/lib",
            env.get("LD_LIBRARY_PATH", ""),
        ]
    )
    env["GST_PLUGIN_PATH"] = os.pathsep.join(
        [
            str(build / "gst-plugins"),
            str(SAVANT / "gst_plugins"),
            str(SAVANT / "adapters/gst/gst_plugins"),
            str(SAVANT / "adapters/ds/gst_plugins"),
            str(Path.home() / ".local/gst-python"),
        ]
    )
    env["GST_REGISTRY"] = str(work / "registry.bin")
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_CPU_NVMM_ALIAS"] = "0"
    env["MAINSTREAM_VA_RENDER_DEVICE"] = "128"
    env["MAINSTREAM_SAMPLE_ROOT"] = str(build)
    cache = build / "savant_compat-cache"
    env["MAINSTREAM_MXR_CACHE"] = str(cache / "mxr")
    env["MODEL_PATH"] = str(cache / "models")
    env["DOWNLOAD_PATH"] = str(cache / "downloads")
    env["CUPY_CACHE_DIR"] = str(cache / "cupy")
    env["NUMBA_CACHE_DIR"] = str(cache / "numba")
    for directory in ("models", "downloads", "mxr", "cupy", "numba"):
        (cache / directory).mkdir(parents=True, exist_ok=True)
    env["LOGLEVEL"] = os.environ.get("LOGLEVEL", "INFO")
    env["PYTHONUNBUFFERED"] = "1"
    env["ZMQ_SRC_ENDPOINT"] = f"router+bind:ipc://{work / 'source.ipc'}"
    env["ZMQ_SINK_ENDPOINT"] = f"dealer+bind:ipc://{work / 'sink.ipc'}"
    for directory in ("models", "downloads", "mxr", "cupy", "numba", "output"):
        (work / directory).mkdir(exist_ok=True)
    return env


def launch(command, cwd, env, log_path):
    def terminate_on_parent_death():
        ctypes.CDLL(None).prctl(1, signal.SIGTERM)

    log = log_path.open("w")
    process = subprocess.Popen(
        [str(part) for part in command],
        cwd=cwd,
        env=env,
        stdout=log,
        stderr=subprocess.STDOUT,
        start_new_session=True,
        preexec_fn=terminate_on_parent_death,
    )
    process._savant_compat_log = log
    return process


def start_container(
    work,
    env,
    services,
    containers,
    name,
    image,
    variables,
    mounts=(),
    labels=(),
    arguments=(),
    network=None,
    aliases=(),
    capabilities=(),
):
    container = f"savant_compat-{os.getpid()}-{name}"
    command = [
        os.environ.get("SAVANT_COMPAT_CONTAINER_CLI", "podman"),
        "run",
        "--rm",
        "--name",
        container,
        "--network",
        network or "host",
    ]
    for alias in aliases:
        command.extend(["--network-alias", alias])
    for capability in capabilities:
        command.extend(["--cap-add", capability])
    for key, value in variables.items():
        command.extend(["-e", f"{key}={value}"])
    for label in labels:
        command.extend(["-l", label])
    for source, destination, *mode in mounts:
        command.extend(["-v", f"{source}:{destination}:{mode[0] if mode else 'ro'}"])
    command.append(image)
    command.extend(arguments)
    services.append(launch(command, SAVANT, env, work / f"service-{name}.log"))
    containers.append(container)


def free_port():
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        return listener.getsockname()[1]


def wait_port(port, processes, timeout=30):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=1):
                return
        except OSError:
            pass
        for process in processes:
            if process.poll() is not None:
                raise AssertionError(f"RTSP service exited with {process.returncode}: {port}")
        time.sleep(0.2)
    raise AssertionError(f"RTSP service did not become ready: {port}")


def wait_http(url, processes, timeout=120):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            with urllib.request.urlopen(url, timeout=2) as response:
                if response.status == 200:
                    return
        except (OSError, urllib.error.URLError):
            pass
        for process in processes:
            if process.poll() is not None:
                raise AssertionError(f"service exited with {process.returncode}: {url}")
        time.sleep(1)
    raise AssertionError(f"service did not become ready: {url}")


def etcd_put(key, value):
    def encoded(data):
        return base64.b64encode(str(data).encode()).decode()

    request = urllib.request.Request(
        "http://127.0.0.1:2379/v3/kv/put",
        data=json.dumps({"key": encoded(key), "value": encoded(value)}).encode(),
        headers={"Content-Type": "application/json"},
    )
    with urllib.request.urlopen(request, timeout=10) as response:
        if response.status != 200:
            raise AssertionError(f"etcd put failed for {key}")


def read_log(path):
    return path.read_text(errors="replace") if path.exists() else ""


def media_clip(media_key):
    media = json.loads((ROOT / "tests/fixtures/savant_compat/media.json").read_text())[media_key]
    clip = ROOT / media["path"]
    if not clip.exists():
        raise FileNotFoundError(
            f"Savant fixture {clip} is missing; run the Savant profile setup or tests/apps/savant_compat/fetch_media.py"
        )
    if clip.is_dir():
        expected_files = json.loads((ROOT / media["sha256_manifest"]).read_text())["files"]
        actual_files = {path.name for path in clip.iterdir() if path.is_file()}
        assert actual_files == set(expected_files), f"unexpected media files in {clip}"
        for name, expected_hash in expected_files.items():
            assert hashlib.sha256((clip / name).read_bytes()).hexdigest() == expected_hash
        return clip
    if "sha256" in media:
        expected = media["sha256"]
    else:
        expected = json.loads((ROOT / media["sha256_manifest"]).read_text())["media"]["sha256"]
    assert hashlib.sha256(clip.read_bytes()).hexdigest() == expected
    return clip


def output_artifacts(work):
    images = (work / "output").glob("*/*/images/*")
    videos = (work / "output").glob("*/*/video.mov")
    return [path for path in (*images, *videos) if path.is_file() and path.stat().st_size > 0]


def artifact_source(path):
    return path.parents[2].name if path.parent.name == "images" else path.parents[1].name


def run_key_value_module(spec, work, build):
    env = environment(work, build)
    (work / "hosts").write_text("127.0.0.1 first\n")
    sink = launch(
        [sys.executable, str(SAVANT / "adapters/gst/sinks/video_files.py")],
        SAVANT,
        dict(
            env,
            ZMQ_ENDPOINT=f"sub+connect:ipc://{work / 'sink.ipc'}",
            SOURCE_ID="",
            DIR_LOCATION=str(work / "output/%source_id/%src_filename"),
            CHUNK_SIZE="0",
        ),
        work / "sink.log",
    )
    modules = []
    source = None
    try:
        config = SAVANT / "samples/key_value_api/module.yml"
        for stage, port, source_endpoint, sink_endpoint, status_name in (
            (
                "second",
                "8081",
                f"router+bind:ipc://{work / 'first-output.ipc'}",
                f"pub+bind:ipc://{work / 'sink.ipc'}",
                "second-status.txt",
            ),
            (
                "first",
                "8080",
                f"sub+bind:ipc://{work / 'source.ipc'}",
                f"dealer+connect:ipc://{work / 'first-output.ipc'}",
                "first-status.txt",
            ),
        ):
            command = [sys.executable, "-m", "savant.entrypoint", str(config)]
            if stage == "second":
                command = proot_with_hosts(work, command)
            modules.append(
                launch(
                    command,
                    SAVANT,
                    dict(
                        env,
                        MODULE_STAGE=stage,
                        WEBSERVER_PORT=port,
                        ZMQ_SRC_ENDPOINT=source_endpoint,
                        ZMQ_SINK_ENDPOINT=sink_endpoint,
                        SAVANT_STATUS_FILEPATH=str(work / status_name),
                        PYTHONPATH=os.pathsep.join(
                            [str(SAVANT / "samples/key_value_api"), env["PYTHONPATH"]]
                        ),
                    ),
                    work / f"module-{stage}.log",
                )
            )
        deadline = time.monotonic() + 120
        statuses = [work / "second-status.txt", work / "first-status.txt"]
        while any(not path.exists() or "running" not in path.read_text() for path in statuses):
            if any(process.poll() is not None for process in modules):
                raise AssertionError("key-value module exited during startup")
            if time.monotonic() >= deadline:
                raise AssertionError("key-value modules did not become ready")
            time.sleep(1)
        source = launch(
            ["bash", str(SAVANT / "adapters/gst/sources/media_files.sh")],
            SAVANT,
            dict(
                env,
                SOURCE_ID="video",
                LOCATION=str(media_clip("road_traffic_300")),
                FILE_TYPE="video",
                ZMQ_ENDPOINT=f"pub+connect:ipc://{work / 'source.ipc'}",
                EOS_ON_FILE_END="false",
                SYNC_OUTPUT="true",
            ),
            work / "source.log",
        )
        if wait_process(source, "source", 300) != 0:
            raise AssertionError("key-value source failed")
        deadline = time.monotonic() + 300
        while True:
            frames = []
            for path in (work / "output").glob("*/*/metadata.json"):
                try:
                    frames.extend(load_frames(path, growing=True))
                except (json.JSONDecodeError, AssertionError):
                    pass
            if len(frames) >= 120:
                output = "".join(
                    read_log(path)
                    for path in (
                        *sorted(work.glob("module-*.log")),
                        work / "source.log",
                        work / "sink.log",
                    )
                )
                stop_process(sink)
                sink = None
                frames = [
                    frame
                    for path in (work / "output").glob("*/*/metadata.json")
                    for frame in load_frames(path)
                ]
                break
            if any(process.poll() is not None and process.returncode != 0 for process in modules):
                raise AssertionError("key-value module failed")
            if time.monotonic() >= deadline:
                raise AssertionError("key-value modules did not produce enough frames")
            time.sleep(0.5)
        summary = validate_result(spec, True, output, {"frames": frames, "work": work})
        print(f"PASS: {spec['name']} {summary}")
        print(output)
    finally:
        for process in (source, *modules, sink):
            stop_process(process)
            if process is not None:
                process._savant_compat_log.close()


def proot_command(work, command):
    sample_root = SAVANT / "samples/face_reid"
    return [
        "proot",
        "-b",
        f"{sample_root / 'src'}:{sample_root}",
        "-b",
        f"{sample_root / 'assets/gallery'}:/gallery",
        "-b",
        f"{work / 'index'}:/index",
        *command,
    ]


def proot_with_hosts(work, command):
    hosts = work / "hosts-overlay"
    hosts.write_text((work / "hosts").read_text() + "\n" + Path("/etc/hosts").read_text())
    nsswitch = work / "nsswitch.conf"
    host_rules = Path("/etc/nsswitch.conf").read_text().splitlines()
    # systemd-resolved runs outside proot and cannot see the bound hosts file.
    nsswitch.write_text(
        "hosts: files dns\n"
        + "\n".join(line for line in host_rules if not line.lstrip().startswith("hosts:"))
        + "\n"
    )
    return ["proot", "-b", f"{hosts}:/etc/hosts", "-b", f"{nsswitch}:/etc/nsswitch.conf", *command]


def prepare_face_index(work, build):
    (work / "index").mkdir()
    env = environment(work, build)
    env["ZMQ_SRC_ENDPOINT"] = f"rep+bind:ipc://{work / 'index-source.ipc'}"
    env["ZMQ_SINK_ENDPOINT"] = f"pub+bind:ipc://{work / 'index-sink.ipc'}"
    env["SAVANT_STATUS_FILEPATH"] = str(work / "index-status.txt")
    env["INDEX_IDLE_TIMEOUT"] = "600"
    env["PYTHONPATH"] = os.pathsep.join([str(SAVANT / "samples/face_reid/src"), env["PYTHONPATH"]])
    config = SAVANT / "samples/face_reid/index_builder.yml"
    module = launch(
        proot_command(work, [sys.executable, "-m", "savant.entrypoint", str(config)]),
        SAVANT,
        env,
        work / "index-module.log",
    )
    client = None
    try:
        deadline = time.monotonic() + 600
        status = work / "index-status.txt"
        while not status.exists() or "running" not in status.read_text():
            if module.poll() is not None:
                raise AssertionError("face index module exited during startup")
            if time.monotonic() >= deadline:
                raise AssertionError("face index module did not become ready")
            time.sleep(1)
        client = launch(
            proot_command(
                work,
                [
                    sys.executable,
                    str(SAVANT / "samples/face_reid/index_builder_client.py"),
                    "--zmq_src_socket",
                    f"req+connect:ipc://{work / 'index-source.ipc'}",
                    "--zmq_sink_socket",
                    f"sub+connect:ipc://{work / 'index-sink.ipc'}",
                    "--index_dir",
                    "/index",
                    "--gallery_dir",
                    "/gallery",
                ],
            ),
            SAVANT,
            env,
            work / "index-client.log",
        )
        if wait_process(client, "face index client", 600) != 0:
            raise AssertionError("face index client failed")
        stop_process(module)
        if not list((work / "index" / "processed_gallery").glob("*.jpeg")):
            raise AssertionError("face gallery produced no indexed faces")
    finally:
        for process in (client, module):
            stop_process(process)
            if process is not None:
                process._savant_compat_log.close()


def run_meta_merge(spec, work, build):
    env = environment(work, build)
    services = []
    containers = []
    processes = []
    sample = SAVANT / "samples/meta_merge"
    try:
        start_container(
            work,
            env,
            services,
            containers,
            "router",
            "ghcr.io/insight-platform/savant-router-x86:savant-latest",
            {
                "PYTHON_MODULE_ROOT": "/opt/python",
                "ZMQ_INGRESS": f"router+bind:ipc://{work / 'input-video.ipc'}",
                "ZMQ_EGRESS_LEFT": f"dealer+bind:ipc://{work / 'left.ipc'}",
                "ZMQ_EGRESS_RIGHT": f"dealer+bind:ipc://{work / 'right.ipc'}",
            },
            mounts=[
                (sample / "src/router/config.json", "/opt/etc/configuration.json"),
                (sample / "src", "/opt/python"),
                (work, str(work), "rw"),
            ],
        )
        start_container(
            work,
            env,
            services,
            containers,
            "meta-merge",
            "ghcr.io/insight-platform/savant-meta-merge-x86:savant-latest",
            {
                "PYTHON_MODULE_ROOT": "/opt/python",
                "ZMQ_INGRESS_LEFT": f"router+bind:ipc://{work / 'meta_merge_left.ipc'}",
                "ZMQ_INGRESS_RIGHT": f"router+bind:ipc://{work / 'meta_merge_right.ipc'}",
                "ZMQ_EGRESS": f"dealer+bind:ipc://{work / 'meta_merge_output.ipc'}",
            },
            mounts=[
                (sample / "src/meta_merge/config.json", "/opt/etc/configuration.json"),
                (sample / "src/meta_merge", "/opt/python"),
                (work, str(work), "rw"),
            ],
        )
        for side, port in (("left", "8081"), ("right", "8082")):
            processes.append(
                launch(
                    [
                        sys.executable,
                        "-m",
                        "savant.entrypoint",
                        str(sample / "src/detector/module.yml"),
                    ],
                    SAVANT,
                    dict(
                        env,
                        MODULE_ROI=side,
                        CODEC="copy",
                        WEBSERVER_PORT=port,
                        ZMQ_SRC_ENDPOINT=f"router+connect:ipc://{work / f'{side}.ipc'}",
                        ZMQ_SINK_ENDPOINT=f"dealer+connect:ipc://{work / f'meta_merge_{side}.ipc'}",
                        SAVANT_STATUS_FILEPATH=str(work / f"{side}-status.txt"),
                        PYTHONPATH=os.pathsep.join([str(sample), env["PYTHONPATH"]]),
                    ),
                    work / f"module-{side}.log",
                )
            )
        processes.append(
            launch(
                [
                    sys.executable,
                    "-m",
                    "savant.entrypoint",
                    str(sample / "src/visualization/module.yml"),
                ],
                SAVANT,
                dict(
                    env,
                    CODEC="jpeg",
                    WEBSERVER_PORT="8083",
                    ZMQ_SRC_ENDPOINT=f"router+connect:ipc://{work / 'meta_merge_output.ipc'}",
                    ZMQ_SINK_ENDPOINT=f"dealer+bind:ipc://{work / 'output-video.ipc'}",
                    SAVANT_STATUS_FILEPATH=str(work / "visualization-status.txt"),
                    PYTHONPATH=os.pathsep.join([str(sample), env["PYTHONPATH"]]),
                ),
                work / "module-visualization.log",
            )
        )
        deadline = time.monotonic() + 600
        statuses = [
            work / "left-status.txt",
            work / "right-status.txt",
            work / "visualization-status.txt",
        ]
        while any(not path.exists() or "running" not in path.read_text() for path in statuses):
            if any(process.poll() is not None for process in processes):
                raise AssertionError("metadata-merge module exited during startup")
            if time.monotonic() >= deadline:
                raise AssertionError("metadata-merge modules did not become ready")
            time.sleep(1)
        sink = launch(
            [sys.executable, str(sample / "test/sink.py")],
            sample / "test",
            dict(
                env,
                ZMQ_SOCKET=f"router+connect:ipc://{work / 'output-video.ipc'}",
                ZMQ_RECEIVE_TIMEOUT_MS="5000",
                MAX_STARTUP_S="600",
                MAX_IDLE_S="60",
            ),
            work / "test-sink.log",
        )
        processes.append(sink)
        time.sleep(1)
        source = launch(
            [sys.executable, str(sample / "test/source.py")],
            sample / "test",
            dict(
                env,
                ZMQ_SOCKET=f"dealer+connect:ipc://{work / 'input-video.ipc'}",
                SOURCE_ID="video",
                ZMQ_SEND_TIMEOUT_MS="10000",
                ZMQ_RECEIVE_TIMEOUT_MS="5000",
                ZMQ_SEND_RETRIES="10",
                ZMQ_RECEIVE_RETRIES="10",
                REPETITIONS="10",
                FRAME_INTERVAL_MS="10",
                POST_EOS_IDLE_S="0",
                FRAME_WIDTH="1280",
                FRAME_HEIGHT="720",
                IMAGE_PATH=str(sample / "test/test_image.jpeg"),
                YOLO_MODEL=str(build / "savant_compat-cache/models/yolo11m.pt"),
            ),
            work / "test-source.log",
        )
        processes.append(source)
        if wait_process(source, "metadata-merge source", 600) != 0:
            raise AssertionError("metadata-merge source failed")
        if wait_process(sink, "metadata-merge sink", 600) != 0:
            raise AssertionError("metadata-merge sink failed")
        output = "".join(read_log(path) for path in sorted(work.glob("*.log")))
        matches = re.findall(r"Frame #\d+: expected=(\d+) detected=(\d+)", output)
        frames = [
            {
                "source_id": "video",
                "metadata": {"objects": [{"label": "person"} for _ in range(int(detected))]},
            }
            for _, detected in matches
        ]
        summary = validate_result(spec, True, output, {"frames": frames, "work": work})
        print(f"PASS: {spec['name']} {summary}")
        print(output)
    finally:
        for process in (*processes, *services):
            stop_process(process)
            if process is not None:
                process._savant_compat_log.close()
        if containers:
            subprocess.run(
                [os.environ.get("SAVANT_COMPAT_CONTAINER_CLI", "podman"), "rm", "-f", *containers],
                check=False,
                capture_output=True,
            )


def run_router(spec, work, build):
    env = environment(work, build)
    services = []
    containers = []
    processes = []
    sockets = work / "zmq"
    sockets.mkdir()
    sample = SAVANT / "samples/router"
    try:
        start_container(
            work,
            env,
            services,
            containers,
            "router",
            "ghcr.io/insight-platform/savant-router-x86:savant-latest",
            {"PYTHON_MODULE_ROOT": "/opt/python", "SCREENSHOT_PERIOD": "1"},
            mounts=[
                (sample / "src/router_config.json", "/opt/etc/configuration.json"),
                (sample / "src", "/opt/python"),
                (sockets, "/tmp/zmq-sockets", "rw"),
            ],
        )
        processes.append(
            launch(
                [
                    sys.executable,
                    "-m",
                    "savant.entrypoint",
                    str(sample / "src/screenshot_maker.yml"),
                ],
                SAVANT,
                dict(
                    env,
                    WEBSERVER_PORT="8081",
                    ZMQ_SRC_ENDPOINT=f"router+connect:ipc://{sockets / 'screenshots.ipc'}",
                    ZMQ_SINK_ENDPOINT=f"pub+bind:ipc://{sockets / 'analytics.ipc'}",
                    SAVANT_STATUS_FILEPATH=str(work / "status.txt"),
                ),
                work / "module.log",
            )
        )
        processes.append(
            launch(
                [sys.executable, str(SAVANT / "adapters/gst/sinks/video_files.py")],
                SAVANT,
                dict(
                    env,
                    ZMQ_ENDPOINT=f"router+connect:ipc://{sockets / 'archive.ipc'}",
                    SOURCE_ID="",
                    DIR_LOCATION=str(work / "archive/%source_id/%src_filename"),
                    CHUNK_SIZE="0",
                ),
                work / "archive-sink.log",
            )
        )
        processes.append(
            launch(
                [sys.executable, str(SAVANT / "adapters/python/sinks/image_files.py")],
                SAVANT,
                dict(
                    env,
                    ZMQ_ENDPOINT=f"sub+connect:ipc://{sockets / 'analytics.ipc'}",
                    SOURCE_ID="",
                    DIR_LOCATION=str(work / "screenshots/%source_id/%src_filename"),
                    SKIP_FRAMES_WITHOUT_OBJECTS="false",
                    CHUNK_SIZE="0",
                ),
                work / "screenshot-sink.log",
            )
        )
        processes.append(
            launch(
                [sys.executable, str(sample / "src/analytics.py")],
                SAVANT,
                dict(env, ZMQ_SRC_ENDPOINT=f"sub+connect:ipc://{sockets / 'analytics.ipc'}"),
                work / "analytics.log",
            )
        )
        deadline = time.monotonic() + 120
        status = work / "status.txt"
        while not status.exists() or "running" not in status.read_text():
            if processes[0].poll() is not None:
                raise AssertionError("screenshot module exited during startup")
            if time.monotonic() >= deadline:
                raise AssertionError("screenshot module did not become ready")
            time.sleep(1)
        processes.append(
            launch(
                ["bash", str(SAVANT / "adapters/gst/sources/video_loop.sh")],
                SAVANT,
                dict(
                    env,
                    SOURCE_ID="video",
                    LOCATION=str(media_clip("shuffle_dance_300")),
                    DOWNLOAD_PATH=env["DOWNLOAD_PATH"],
                    ZMQ_ENDPOINT=f"pub+connect:ipc://{sockets / 'input-video.ipc'}",
                    SYNC_OUTPUT="true",
                ),
                work / "source.log",
            )
        )
        deadline = time.monotonic() + 180
        while True:
            screenshots = list((work / "screenshots").glob("*/*/images/*.jpeg"))
            metadata = list((work / "archive").glob("*/*/metadata.json"))
            frames = []
            for path in metadata:
                try:
                    frames.extend(load_frames(path))
                except (json.JSONDecodeError, AssertionError):
                    pass
            if screenshots and len(frames) >= 12:
                output = "".join(read_log(path) for path in sorted(work.glob("*.log")))
                for process in processes[1:3]:
                    stop_process(process)
                frames = [frame for path in metadata for frame in load_frames(path)]
                break
            if any(process.poll() is not None and process.returncode != 0 for process in processes):
                raise AssertionError("router component failed")
            if time.monotonic() >= deadline:
                raise AssertionError("router did not produce archive and screenshot output")
            time.sleep(0.5)
        summary = validate_result(spec, True, output, {"frames": frames, "work": work})
        print(f"PASS: {spec['name']} {summary}")
        print(output)
    finally:
        for process in (*processes, *services):
            stop_process(process)
            if process is not None:
                process._savant_compat_log.close()
        if containers:
            subprocess.run(
                [os.environ.get("SAVANT_COMPAT_CONTAINER_CLI", "podman"), "rm", "-f", *containers],
                check=False,
                capture_output=True,
            )


def run_rtsp_compat(spec, work, build):
    env = environment(work, build)
    services = []
    containers = []
    processes = []
    try:
        start_container(
            work,
            env,
            services,
            containers,
            "camera",
            "docker.io/bluenviron/mediamtx:1.15.3",
            {
                "MTX_RTSPADDRESS": ":8556",
                "MTX_RTPADDRESS": ":9000",
                "MTX_RTCPADDRESS": ":9001",
                "MTX_RTMP": "no",
                "MTX_HLS": "no",
                "MTX_WEBRTC": "no",
                "MTX_SRT": "no",
            },
        )
        wait_port(8556, services)
        start_container(
            work,
            env,
            services,
            containers,
            "sink-server",
            "docker.io/bluenviron/mediamtx:1.15.3",
            {
                "MTX_RTSPADDRESS": ":8557",
                "MTX_RTPADDRESS": ":9002",
                "MTX_RTCPADDRESS": ":9003",
                "MTX_RTMP": "no",
                "MTX_HLS": "no",
                "MTX_WEBRTC": "no",
                "MTX_SRT": "no",
            },
        )
        wait_port(8557, services)
        clip = media_clip("road_traffic_60")
        processes.append(
            launch(
                [
                    "ffmpeg",
                    "-re",
                    "-stream_loop",
                    "-1",
                    "-i",
                    str(clip),
                    "-c:v",
                    "copy",
                    "-an",
                    "-f",
                    "rtsp",
                    "-rtsp_transport",
                    "tcp",
                    "rtsp://127.0.0.1:8556/camera",
                ],
                SAVANT,
                env,
                work / "publisher.log",
            )
        )
        time.sleep(3)
        processes.append(
            launch(
                ["bash", str(SAVANT / "adapters/gst/sources/ffmpeg.sh")],
                SAVANT,
                dict(
                    env,
                    SOURCE_ID="test",
                    URI="rtsp://127.0.0.1:8556/camera",
                    FFMPEG_PARAMS="rtsp_transport=tcp",
                    ZMQ_ENDPOINT=f"pub+connect:ipc://{work / 'input-video.ipc'}",
                    EOS_ON_START="false",
                    SYNC_OUTPUT="true",
                ),
                work / "receiver.log",
            )
        )
        processes.append(
            launch(
                [sys.executable, "-m", "adapters.ds.sinks.always_on_rtsp"],
                SAVANT,
                dict(
                    env,
                    ZMQ_ENDPOINT=f"sub+bind:ipc://{work / 'input-video.ipc'}",
                    SOURCE_ID="test",
                    STUB_FILE_LOCATION=str(
                        SAVANT / "samples/assets/stub_imgs/smpte100_1280x720.jpeg"
                    ),
                    DEV_MODE="False",
                    RTSP_URI="rtsp://127.0.0.1:8557/stream",
                ),
                work / "broadcaster.log",
            )
        )
        deadline = time.monotonic() + 120
        probe = None
        while time.monotonic() < deadline:
            result = subprocess.run(
                [
                    "ffprobe",
                    "-rtsp_transport",
                    "tcp",
                    "-v",
                    "error",
                    "-show_entries",
                    "stream=codec_name,width,height",
                    "-of",
                    "json",
                    "rtsp://127.0.0.1:8557/stream/test",
                ],
                check=False,
                capture_output=True,
                text=True,
                timeout=10,
            )
            if result.returncode == 0 and "codec_name" in result.stdout:
                probe = work / "probe.json"
                probe.write_text(result.stdout)
                break
            if any(process.poll() is not None and process.returncode != 0 for process in processes):
                raise AssertionError("RTSP compatibility component failed")
            time.sleep(2)
        if probe is None:
            raise AssertionError("re-broadcast RTSP stream did not become available")
        output = "".join(read_log(path) for path in sorted(work.glob("*.log"))) + result.stdout
        stream = json.loads(probe.read_text())["streams"][0]
        frames = [
            {
                "source_id": "test",
                "width": stream["width"],
                "height": stream["height"],
                "metadata": {"objects": []},
            }
        ]
        summary = validate_result(spec, True, output, {"frames": frames, "work": work})
        print(f"PASS: {spec['name']} {summary}")
        print(output)
    finally:
        for process in (*processes, *services):
            stop_process(process)
            if process is not None:
                process._savant_compat_log.close()
        if containers:
            subprocess.run(
                [os.environ.get("SAVANT_COMPAT_CONTAINER_CLI", "podman"), "rm", "-f", *containers],
                check=False,
                capture_output=True,
            )


def run_watchdog(spec, work, build):
    env = environment(work, build)
    services = []
    containers = []
    processes = []
    sockets = work / "zmq"
    sockets.mkdir()
    (work / "buffer").mkdir()
    try:
        services.append(
            launch(
                [
                    os.environ.get("SAVANT_COMPAT_CONTAINER_CLI", "podman"),
                    "system",
                    "service",
                    "--time=0",
                    f"unix://{work / 'podman.sock'}",
                ],
                SAVANT,
                env,
                work / "service-podman.log",
            )
        )
        while not (work / "podman.sock").exists():
            time.sleep(0.2)
        network = f"savant_compat-{os.getpid()}"
        subprocess.run(
            [os.environ.get("SAVANT_COMPAT_CONTAINER_CLI", "podman"), "network", "create", network],
            check=True,
            capture_output=True,
        )
        start_container(
            work,
            env,
            services,
            containers,
            "buffer",
            "ghcr.io/insight-platform/savant-adapters-py:latest",
            {
                "WEBSERVER_PORT": "8000",
                "ZMQ_SRC_ENDPOINT": "sub+bind:ipc:///tmp/zmq-sockets/buffer.ipc",
                "ZMQ_SINK_ENDPOINT": "dealer+connect:ipc:///tmp/zmq-sockets/input-video.ipc",
                "BUFFER_PATH": "/tmp/savant-adapter/buffer",
                "BUFFER_LEN": "1000",
                "STATS_LOG_INTERVAL": "1",
            },
            mounts=[
                (sockets, "/tmp/zmq-sockets", "rw"),
                (work / "buffer", "/tmp/savant-adapter/buffer", "rw"),
            ],
            arguments=["python", "-m", "adapters.python.bridge.buffer"],
            network=network,
            aliases=["buffer"],
        )
        start_container(
            work,
            env,
            services,
            containers,
            "client",
            "ghcr.io/insight-platform/savant-adapters-py:latest",
            {"ZMQ_SINK_ENDPOINT": "router+bind:ipc:///tmp/zmq-sockets/input-video.ipc"},
            mounts=[
                (sockets, "/tmp/zmq-sockets", "rw"),
                (
                    SAVANT / "samples/pipeline_watchdog/client.py",
                    "/opt/savant/src/client.py",
                ),
                (SAVANT / "savant/client", "/opt/savant/savant/client"),
            ],
            labels=[
                "queue-client-label1=1",
                "queue-client-label2=2",
                "egress-client-label=egress-client-value",
            ],
            arguments=["python", "/opt/savant/src/client.py"],
            network=network,
        )
        start_container(
            work,
            env,
            services,
            containers,
            "source",
            "ghcr.io/insight-platform/savant-adapters-gstreamer:latest",
            {
                "LOCATION": "/data/clip.mp4",
                "DOWNLOAD_PATH": "/tmp",
                "ZMQ_ENDPOINT": "pub+connect:ipc:///tmp/zmq-sockets/buffer.ipc",
                "SOURCE_ID": "city-traffic",
                "SYNC_OUTPUT": "True",
            },
            mounts=[
                (media_clip("road_traffic_60"), "/data/clip.mp4"),
                (sockets, "/tmp/zmq-sockets", "rw"),
            ],
            labels=["ingress-client-label=3"],
            arguments=["/opt/savant/adapters/gst/sources/video_loop.sh"],
            network=network,
        )
        start_container(
            work,
            env,
            services,
            containers,
            "watchdog",
            "ghcr.io/insight-platform/savant-watchdog:latest",
            {"CONFIG_FILE_PATH": "/app/config.yml", "LOGLEVEL": "DEBUG"},
            mounts=[
                (work / "podman.sock", "/var/run/docker.sock", "rw"),
                (SAVANT / "samples/pipeline_watchdog/config.yml", "/app/config.yml"),
            ],
            network=network,
        )
        deadline = time.monotonic() + 420
        recovered = False
        while time.monotonic() < deadline:
            watchdog_log = read_log(work / "service-watchdog.log")
            buffer_log = read_log(work / "service-buffer.log")
            if "executing action=restart" in watchdog_log and re.search(
                r"Received (?:[7-9]\d|[1-9]\d{2,}), pushed", buffer_log
            ):
                recovered = True
                break
            if any(
                process.poll() is not None and process.returncode != 0
                for process in (*processes, *services)
            ):
                raise AssertionError("watchdog component failed")
            time.sleep(1)
        if not recovered:
            raise AssertionError("watchdog did not restart the stalled source and resume delivery")
        output = (
            watchdog_log
            + read_log(work / "service-buffer.log")
            + read_log(work / "service-source.log")
        )
        frames = [{"source_id": "city-traffic", "metadata": {"objects": []}}]
        summary = validate_result(spec, True, output, {"frames": frames, "work": work})
        print(f"PASS: {spec['name']} {summary}")
        print(output)
    finally:
        for process in (*processes, *services):
            stop_process(process)
            if process is not None:
                process._savant_compat_log.close()
        if containers:
            subprocess.run(
                [os.environ.get("SAVANT_COMPAT_CONTAINER_CLI", "podman"), "rm", "-f", *containers],
                check=False,
                capture_output=True,
            )
        if "network" in locals():
            subprocess.run(
                [os.environ.get("SAVANT_COMPAT_CONTAINER_CLI", "podman"), "network", "rm", network],
                check=False,
                capture_output=True,
            )


def run_retina(spec, work, build):
    env = environment(work, build)
    services = []
    containers = []
    processes = []
    sockets = work / "zmq"
    sockets.mkdir()
    network = f"savant_compat-{os.getpid()}"
    sample = SAVANT / "samples/retina_rtsp_rtcp_sr"
    try:
        subprocess.run(
            [os.environ.get("SAVANT_COMPAT_CONTAINER_CLI", "podman"), "network", "create", network],
            check=True,
            capture_output=True,
        )
        start_container(
            work,
            env,
            services,
            containers,
            "mediamtx-src",
            "docker.io/bluenviron/mediamtx:1.12.0",
            {},
            mounts=[
                (sample / "src/mediamtx.yml", "/opt/mediamtx/mediamtx.yml"),
                (ROOT / "data/clouds.mp4", "/data/clouds.mp4"),
            ],
            arguments=["/opt/mediamtx/mediamtx.yml"],
            network=network,
            aliases=["mediamtx-src"],
        )
        time.sleep(5)
        start_container(
            work,
            env,
            services,
            containers,
            "publisher",
            "docker.io/jrottenberg/ffmpeg:7.1-ubuntu2404",
            {},
            mounts=[(ROOT / "data/clouds.mp4", "/data/clouds.mp4")],
            arguments=[
                "-nostdin",
                "-re",
                "-stream_loop",
                "-1",
                "-i",
                "/data/clouds.mp4",
                "-c",
                "copy",
                "-bsf:v",
                "h264_mp4toannexb",
                "-f",
                "rtsp",
                "-rtsp_transport",
                "tcp",
                "rtsp://127.0.0.1:554/source",
            ],
            network=f"container:savant_compat-{os.getpid()}-mediamtx-src",
        )
        start_container(
            work,
            env,
            services,
            containers,
            "mediamtx-re",
            "docker.io/bluenviron/mediamtx:1.12.0",
            {},
            mounts=[(sample / "src/mediamtx_re.yml", "/opt/mediamtx/mediamtx.yml")],
            arguments=["/opt/mediamtx/mediamtx.yml"],
            network=network,
            aliases=["mediamtx-re"],
        )
        start_container(
            work,
            env,
            services,
            containers,
            "retina",
            "ghcr.io/insight-platform/savant-retina-rtsp-x86:savant-latest",
            {
                "RUST_LOG": "info",
                "ZMQ_ENDPOINT": "pub+connect:ipc:///tmp/zmq-sockets/input-video.ipc",
                "RTSP_MAIN_URI": "rtsp://mediamtx-re:554/main",
                "RTSP_OVERLAY_URI": "rtsp://mediamtx-re:554/overlay",
            },
            mounts=[
                (sample / "src/rtsp_configuration.json", "/opt/etc/configuration.json"),
                (sockets, "/tmp/zmq-sockets", "rw"),
            ],
            network=network,
        )
        processes.append(
            launch(
                [
                    "proot",
                    "-b",
                    f"{sample / 'src'}:/opt/savant/stitching",
                    sys.executable,
                    "-m",
                    "savant.entrypoint",
                    str(sample / "src/module.yml"),
                ],
                SAVANT,
                dict(
                    env,
                    ZMQ_SRC_ENDPOINT=f"sub+bind:ipc://{sockets / 'input-video.ipc'}",
                    ZMQ_SINK_ENDPOINT=f"dealer+bind:ipc://{sockets / 'output-video.ipc'}",
                    WIDTH="1280",
                    HEIGHT="720",
                    BITRATE="16000000",
                    MAXBITRATE="16000000",
                    COMBINE_FRAMES_QUEUE_SIZE="60",
                    PYTHONPATH=os.pathsep.join(["/opt/savant", env["PYTHONPATH"]]),
                ),
                work / "module.log",
            )
        )
        processes.append(
            launch(
                [sys.executable, str(SAVANT / "adapters/gst/sinks/video_files.py")],
                SAVANT,
                dict(
                    env,
                    ZMQ_ENDPOINT=f"router+connect:ipc://{sockets / 'output-video.ipc'}",
                    SOURCE_ID="composition",
                    DIR_LOCATION=str(work / "output/%source_id/%src_filename"),
                    CHUNK_SIZE="0",
                ),
                work / "sink.log",
            )
        )
        deadline = time.monotonic() + 240
        while True:
            frames = []
            for path in (work / "output").glob("*/*/metadata.json"):
                try:
                    frames.extend(load_frames(path))
                except (json.JSONDecodeError, AssertionError):
                    pass
            if len(frames) >= spec.get("min_frames", 1):
                output = "".join(read_log(path) for path in sorted(work.glob("*.log")))
                for process in processes[1:]:
                    stop_process(process)
                frames = [
                    frame
                    for path in (work / "output").glob("*/*/metadata.json")
                    for frame in load_frames(path)
                ]
                break
            if any(
                process.poll() is not None and process.returncode != 0
                for process in (*processes, *services)
            ):
                raise AssertionError("Retina RTCP component failed")
            if time.monotonic() >= deadline:
                raise AssertionError("Retina RTCP sample did not produce composition output")
            time.sleep(1)
        summary = validate_result(spec, True, output, {"frames": frames, "work": work})
        print(f"PASS: {spec['name']} {summary}")
        print(output)
    finally:
        for process in (*processes, *services):
            stop_process(process)
            if process is not None:
                process._savant_compat_log.close()
        if containers:
            subprocess.run(
                [os.environ.get("SAVANT_COMPAT_CONTAINER_CLI", "podman"), "rm", "-f", *containers],
                check=False,
                capture_output=True,
            )
        subprocess.run(
            [os.environ.get("SAVANT_COMPAT_CONTAINER_CLI", "podman"), "network", "rm", network],
            check=False,
            capture_output=True,
        )


def tracker_sample_root(work, build, backend):
    libraries = {"nvdcf": "libnvds_nvdcf.so", "iou": "libnvds_nvmot_iou.so"}
    library = (build / "libs" / libraries[backend]).resolve()
    if not library.is_file():
        raise RuntimeError(f"Savant tracker build is missing {library}")
    sample_root = work / "sample-root"
    lib_dir = sample_root / "lib"
    lib_dir.mkdir(parents=True)
    (lib_dir / "libnvds_nvmultiobjecttracker.so").symlink_to(library)
    return sample_root


def configure_kvs_paths(env):
    home = Path.home() / "Dev"
    sdk = Path(env.get("KVS_SDK_BASE_DIR", home / "mainstream-kvs-sdk"))
    deps = Path(env.get("KVS_DEPS_DIR", home / "mainstream-kvs-deps"))
    consumer = Path(env.get("KVS_CONSUMER_DIR", home / "mainstream-kvs-consumer"))
    wrapper = Path(env.get("SAVANT_KVS_PYTHONPATH", ROOT / "build/savant-kvs"))
    env["LD_LIBRARY_PATH"] = os.pathsep.join(
        [str(sdk / "dist/lib"), str(deps / "usr/lib"), env["LD_LIBRARY_PATH"]]
    )
    env["PYTHONPATH"] = os.pathsep.join([str(wrapper), str(consumer), env["PYTHONPATH"]])


def run_module(spec, work, build):
    if spec["kind"] == "multiple_gige":
        sys.path.insert(0, str(ROOT / "tests/apps/savant_gige"))
        from gige_acceptance import run_gige

        return run_gige(spec, work, build)
    if spec["kind"] == "retina_rtsp_rtcp_sr":
        return run_retina(spec, work, build)
    if spec["kind"] == "pipeline_watchdog":
        return run_watchdog(spec, work, build)
    if spec["kind"] == "rtsp_cam_compatibility_test":
        return run_rtsp_compat(spec, work, build)
    if spec["kind"] == "router":
        return run_router(spec, work, build)
    if spec["kind"] == "meta_merge":
        return run_meta_merge(spec, work, build)
    if spec["kind"] == "key_value_api":
        return run_key_value_module(spec, work, build)
    if spec["kind"] == "face_reid":
        prepare_face_index(work, build)
    env = environment(work, build)
    if backend := spec.get("tracker"):
        env["MAINSTREAM_SAMPLE_ROOT"] = str(tracker_sample_root(work, build, backend))
    if spec["kind"] == "aws_kinesis":
        configure_kvs_paths(env)
    source_id = spec.get("source_id", "test-source")
    env["SOURCE_ID"] = source_id
    sink_log = work / "sink.log"
    sink_script = (
        "adapters/gst/sinks/video_files.py"
        if spec.get("sink") == "video"
        else "adapters/python/sinks/image_files.py"
    )
    sink = launch(
        [sys.executable, str(SAVANT / sink_script)],
        SAVANT,
        dict(
            env,
            ZMQ_ENDPOINT=(
                f"sub+connect:ipc://{work / 'sink.ipc'}"
                if spec["kind"]
                in {"buffer_adapter", "kafka_redis", "source_adapter_with_json_metadata"}
                else f"router+connect:ipc://{work / ('draw-sink.ipc' if spec['kind'] == 'aws_kinesis' else 'sink.ipc')}"
            ),
            SOURCE_ID="",
            DIR_LOCATION=str(work / "output/%source_id/%src_filename"),
            SKIP_FRAMES_WITHOUT_OBJECTS="false",
            CHUNK_SIZE="0",
        ),
        sink_log,
    )
    module = None
    sources = []
    services = []
    containers = []
    kvs_server = None
    kvs_api_port = None
    try:
        time.sleep(1)
        sample_name = spec.get("module_sample", spec.get("sample", spec["name"]))
        config_name = spec.get("module_config", spec["config"])
        if spec["kind"] == "face_reid":
            config_name = "module.yml"
        config = SAVANT / "samples" / sample_name / config_name
        if spec["name"] == "fisheye_line_crossing":
            from omegaconf import OmegaConf

            overlay = OmegaConf.load(config)
            overlay.parameters.send_stats = False
            config = work / "module.yml"
            OmegaConf.save(overlay, config)
        module_log = work / "module.log"
        module_env = dict(env)
        module_env.update({str(key): str(value) for key, value in (spec.get("env") or {}).items()})
        if spec["name"] == "panoptic_driving_perception":
            # This module uses the PyTorch runtime instead of MIGraphX.
            torch_runtime = build / "rocm-runtime"
            if not torch_runtime.is_dir():
                torch_runtime = ROOT / "build/rocm-runtime"
            module_env["LD_LIBRARY_PATH"] = os.pathsep.join(
                [str(torch_runtime), module_env["LD_LIBRARY_PATH"]]
            )
        module_env.setdefault("WEBSERVER_PORT", str(free_port()))
        sample_root = SAVANT / "samples" / sample_name
        if spec["kind"] == "face_reid":
            sample_root /= "src"
        module_env["PYTHONPATH"] = os.pathsep.join([str(sample_root), module_env["PYTHONPATH"]])
        media_key = spec.get("media", "tao474" if spec["kind"] == "embedded" else "road_traffic_60")
        if spec["kind"] == "embedded":
            module_env["URI"] = media_clip(media_key).resolve().as_uri()
        module_env["SAVANT_STATUS_FILEPATH"] = str(work / "status.txt")
        input_specs = spec.get("inputs")
        if spec["kind"] == "multiple_rtsp":
            input_specs = [
                {
                    "source_id": "city-traffic",
                    "adapter": "rtsp",
                    "port": 8554,
                    "media": "Free_City_Street_Footage_60",
                },
                {
                    "source_id": "town-centre",
                    "adapter": "rtsp",
                    "port": 8555,
                    "media": "AVG-TownCentre_60",
                },
            ]
        elif spec["kind"] == "mjpeg_usb_cam":
            input_specs = [
                {"source_id": "video", "adapter": "ffmpeg", "uri": "/dev/video0", "sync": "false"}
            ]
        elif spec["kind"] == "kafka_redis":
            input_specs = [
                {
                    "source_id": "city-traffic",
                    "adapter": "video_loop",
                    "media": "Free_City_Street_Footage_60",
                    "zmq_endpoint": f"pub+bind:ipc://{work / 'loop-source.ipc'}",
                }
            ]
            module_env["ZMQ_SRC_ENDPOINT"] = f"sub+bind:ipc://{work / 'source.ipc'}"
            module_env["ZMQ_SINK_ENDPOINT"] = f"pub+bind:ipc://{work / 'sink.ipc'}"
            (work / "hosts").write_text("127.0.0.1 kafka keydb\n")
            start_container(
                work,
                env,
                services,
                containers,
                "kafka",
                "docker.io/bitnamilegacy/kafka:4.0.0-debian-12-r10",
                {
                    "KAFKA_CFG_NODE_ID": "0",
                    "KAFKA_CFG_PROCESS_ROLES": "controller,broker",
                    "KAFKA_CFG_CONTROLLER_QUORUM_VOTERS": "0@localhost:9093",
                    "KAFKA_CFG_LISTENERS": "PLAINTEXT://:9092,CONTROLLER://:9093",
                    "KAFKA_CFG_ADVERTISED_LISTENERS": "PLAINTEXT://localhost:9092",
                    "KAFKA_CFG_LISTENER_SECURITY_PROTOCOL_MAP": "CONTROLLER:PLAINTEXT,PLAINTEXT:PLAINTEXT",
                    "KAFKA_CFG_CONTROLLER_LISTENER_NAMES": "CONTROLLER",
                    "KAFKA_CFG_INTER_BROKER_LISTENER_NAME": "PLAINTEXT",
                },
            )
            start_container(
                work,
                env,
                services,
                containers,
                "keydb",
                "docker.io/eqalpha/keydb:x86_64_v6.3.3",
                {},
            )
            time.sleep(15)
            topic = f"savant_compat-{os.getpid()}"
            adapter_env = {
                "KAFKA_BROKERS": "kafka:9092",
                "KAFKA_TOPIC": topic,
                "KAFKA_CREATE_TOPIC": "True",
                "KAFKA_CREATE_TOPIC_NUM_PARTITIONS": "1",
                "KAFKA_CREATE_TOPIC_REPLICATION_FACTOR": "1",
                "REDIS_HOST": "keydb",
                "REDIS_PORT": "6379",
                "REDIS_DB": "0",
                "REDIS_TTL_SECONDS": "60",
            }
            services.append(
                launch(
                    proot_with_hosts(
                        work, [sys.executable, "-m", "adapters.python.sinks.kafka_redis"]
                    ),
                    SAVANT,
                    dict(
                        env,
                        ZMQ_ENDPOINT=f"sub+connect:ipc://{work / 'loop-source.ipc'}",
                        **adapter_env,
                    ),
                    work / "service-kafka-redis-sink.log",
                )
            )
            services.append(
                launch(
                    proot_with_hosts(
                        work, [sys.executable, "-m", "adapters.python.sources.kafka_redis"]
                    ),
                    SAVANT,
                    dict(
                        env,
                        ZMQ_ENDPOINT=f"pub+connect:ipc://{work / 'source.ipc'}",
                        KAFKA_GROUP_ID=topic,
                        **adapter_env,
                    ),
                    work / "service-kafka-redis-source.log",
                )
            )
        elif spec["kind"] == "aws_kinesis":
            sys.path.insert(0, str(ROOT / "tests/apps/kvs_local"))
            from kvs_local import KvsLocalServer

            kvs_server = KvsLocalServer()
            kvs_server.start()
            os.environ["KVS_CAPTURE_PATH"] = str(work / "upload.mkv")
            kvs_api_port = free_port()
            mongo_port = free_port()
            start_container(
                work,
                env,
                services,
                containers,
                "mongo",
                "docker.io/library/mongo:7.0.8",
                {
                    "MONGO_INITDB_ROOT_USERNAME": "admin",
                    "MONGO_INITDB_ROOT_PASSWORD": "admin",
                },
                arguments=["mongod", "--port", str(mongo_port), "--bind_ip_all"],
            )
            wait_port(mongo_port, services, timeout=120)
            aws_env = {
                "AWS_REGION": "us-east-1",
                "AWS_ACCESS_KEY": "local",
                "AWS_SECRET_KEY": "local",
                "AWS_ENDPOINT_URL": kvs_server.endpoint,
                "CONTROL_PLANE_URI": kvs_server.endpoint,
            }
            mongo_env = {
                "MONGO_URI": f"mongodb://admin:admin@127.0.0.1:{mongo_port}",
                "MONGO_DB": "kvs_sample",
                "MONGO_COLLECTION": "kvs_sample",
            }
            env["USE_ABSOLUTE_TIMESTAMPS"] = "True"
            module_env.update(
                {
                    **aws_env,
                    **mongo_env,
                    "CODEC": "copy",
                    "ZMQ_SRC_ENDPOINT": f"router+bind:ipc://{work / 'source.ipc'}",
                    "ZMQ_SINK_ENDPOINT": f"pub+bind:ipc://{work / 'sink.ipc'}",
                }
            )
            draw_env = dict(
                env,
                **aws_env,
                **mongo_env,
                CODEC="jpeg",
                ZMQ_SRC_ENDPOINT=f"sub+bind:ipc://{work / 'draw-source.ipc'}",
                ZMQ_SINK_ENDPOINT=f"dealer+bind:ipc://{work / 'draw-sink.ipc'}",
                SAVANT_STATUS_FILEPATH=str(work / "draw-status.txt"),
                WEBSERVER_PORT=str(free_port()),
            )
            services.append(
                launch(
                    [
                        sys.executable,
                        "-m",
                        "savant.entrypoint",
                        str(SAVANT / "samples/aws_kinesis/draw_func.yml"),
                    ],
                    SAVANT,
                    draw_env,
                    work / "service-draw-func.log",
                )
            )
            # The stock sink writes its logging configuration beside the script.
            kvs_sink_dir = SAVANT / "adapters/gst/sinks"
            kvs_sink = work / "multistream_kvs.py"
            shutil.copyfile(kvs_sink_dir / kvs_sink.name, kvs_sink)
            shutil.copyfile(
                kvs_sink_dir / "kvs_log_configuration.template",
                work / "kvs_log_configuration.template",
            )
            services.append(
                launch(
                    [sys.executable, str(kvs_sink)],
                    SAVANT,
                    dict(
                        env,
                        **aws_env,
                        ZMQ_ENDPOINT=f"sub+connect:ipc://{work / 'sink.ipc'}",
                        STREAM_NAME_PREFIX="savant-sample-",
                        ALLOW_CREATE_STREAM="True",
                    ),
                    work / "service-kvs-sink.log",
                )
            )
            services.append(
                launch(
                    [sys.executable, "-m", "adapters.gst.sources.kvs"],
                    SAVANT,
                    dict(
                        env,
                        **aws_env,
                        ZMQ_ENDPOINT=f"pub+connect:ipc://{work / 'draw-source.ipc'}",
                        SOURCE_ID="video",
                        STREAM_NAME="savant-sample-video",
                        TIMESTAMP="-1m",
                        PLAYING="False",
                        SYNC_OUTPUT="True",
                        API_PORT=str(kvs_api_port),
                    ),
                    work / "service-kvs-source.log",
                )
            )
            input_specs = [
                {
                    "source_id": "video",
                    "media": "Free_City_Street_Footage_60",
                    "eos_on_file_end": "true",
                }
            ]
        elif spec["kind"] == "source_adapter_with_json_metadata":
            input_specs = [
                {
                    "source_id": "coco-images",
                    "media": "json_metadata",
                    "file_type": "image",
                    "read_metadata": "TRUE",
                    "zmq_endpoint": f"req+connect:ipc://{work / 'source.ipc'}",
                }
            ]
            module_env["ZMQ_SRC_ENDPOINT"] = f"rep+bind:ipc://{work / 'source.ipc'}"
            module_env["ZMQ_SINK_ENDPOINT"] = f"pub+bind:ipc://{work / 'sink.ipc'}"
        elif spec["kind"] == "buffer_adapter":
            input_specs = [
                {"source_id": "city-traffic", "adapter": "video_loop", "media": "road_traffic_300"}
            ]
            module_env["ZMQ_SRC_ENDPOINT"] = f"router+bind:ipc://{work / 'source.ipc'}"
            module_env["ZMQ_SINK_ENDPOINT"] = f"pub+bind:ipc://{work / 'sink.ipc'}"
            (work / "buffer").mkdir()
            services.append(
                launch(
                    [sys.executable, "-m", "adapters.python.bridge.buffer"],
                    SAVANT,
                    dict(
                        env,
                        WEBSERVER_PORT="8081",
                        ZMQ_SRC_ENDPOINT=f"sub+bind:ipc://{work / 'buffer.ipc'}",
                        ZMQ_SINK_ENDPOINT=f"dealer+connect:ipc://{work / 'source.ipc'}",
                        BUFFER_PATH=str(work / "buffer"),
                        BUFFER_LEN="1000",
                        STATS_LOG_INTERVAL="1",
                    ),
                    work / "service-buffer.log",
                )
            )
        elif input_specs is None and spec["kind"] in DIRECT_SOURCE_KINDS:
            input_specs = [spec]
        if len(input_specs or []) > 1 or any(
            item.get("adapter") in ("rtsp", "ffmpeg", "jpeg") for item in input_specs or []
        ):
            module_env["ZMQ_SRC_ENDPOINT"] = f"sub+bind:ipc://{work / 'source.ipc'}"
        if len(input_specs or []) > 1:
            source_id = ""
            env.pop("SOURCE_ID", None)
            module_env.pop("SOURCE_ID", None)
        if spec["name"] in {"traffic_meter", "intersection_traffic_meter", "fisheye_line_crossing"}:
            (work / "hosts").write_text("127.0.0.1 telegraf graphite\n")
            (work / "metrics.out").touch()
            (work / "metrics.out").chmod(0o666)
            start_container(
                work,
                env,
                services,
                containers,
                "telegraf",
                "docker.io/library/telegraf:1.32",
                {},
                mounts=[
                    (
                        ROOT / "tests/fixtures/savant_compat/telegraf.conf",
                        "/etc/telegraf/telegraf.conf",
                    ),
                    (work / "metrics.out", "/tmp/metrics.out", "rw"),
                ],
                capabilities=["NET_RAW", "NET_BIND_SERVICE"],
            )
            time.sleep(3)
        if (
            spec["kind"] in {"conditional", "scene_change"}
            or spec["name"] == "output_converter_metadata"
        ):
            (work / "hosts").write_text("127.0.0.1 etcd keydb kafka jaeger\n")
            module_env["MAINSTREAM_ETCD_HOSTS"] = "127.0.0.1:2379"
            start_container(
                work,
                env,
                services,
                containers,
                "etcd",
                "docker.io/bitnamilegacy/etcd:3.6.4-debian-12-r4",
                {
                    "ALLOW_NONE_AUTHENTICATION": "yes",
                    "ETCD_LISTEN_CLIENT_URLS": "http://0.0.0.0:2379",
                    "ETCD_ADVERTISE_CLIENT_URLS": "http://127.0.0.1:2379",
                },
            )
            wait_http("http://127.0.0.1:2379/health", services)
            if spec["name"] == "output_converter_metadata":
                etcd_put(
                    f"savant/source/{source_id}",
                    '{"confidence_threshold": 0.25, "nms_iou_threshold": 0.45}',
                )
        if spec["kind"] == "telemetry":
            start_container(
                work,
                env,
                services,
                containers,
                "otelcol",
                "docker.io/otel/opentelemetry-collector:0.114.0",
                {},
                mounts=[
                    (ROOT / "tests/fixtures/savant_compat/otelcol.yml", "/etc/otelcol/config.yml")
                ],
                arguments=["--config=/etc/otelcol/config.yml"],
            )
            time.sleep(3)
        module_command = [sys.executable, "-m", "savant.entrypoint", str(config)]
        if spec["kind"] == "face_reid":
            module_command = proot_command(work, module_command)
        elif (work / "hosts").exists() and spec["name"] != "output_converter_metadata":
            module_command = proot_with_hosts(work, module_command)
        module = launch(
            module_command,
            SAVANT,
            module_env,
            module_log,
        )
        if input_specs is not None:
            deadline = time.monotonic() + spec.get("startup_timeout", 600)
            while (
                not (work / "status.txt").exists()
                or "running" not in (work / "status.txt").read_text()
            ):
                if module.poll() is not None:
                    raise AssertionError(f"module exited during startup with {module.returncode}")
                if time.monotonic() >= deadline:
                    raise AssertionError("module did not become ready")
                time.sleep(1)
            for index, input_spec in enumerate(input_specs):
                adapter = input_spec.get("adapter", "media")
                if adapter == "rtsp":
                    container_env = {
                        "MTX_RTSPADDRESS": f":{input_spec['port']}",
                        "MTX_RTPADDRESS": f":{8000 + index * 2}",
                        "MTX_RTCPADDRESS": f":{8001 + index * 2}",
                        "MTX_RTMPADDRESS": f":{1935 + index * 10}",
                        "MTX_HLSADDRESS": f":{8888 + index * 10}",
                        "MTX_WEBRTCADDRESS": f":{8889 + index * 10}",
                        "MTX_WEBRTCLOCALUDPADDRESS": f":{8189 + index * 10}",
                        "MTX_SRTADDRESS": f":{8890 + index * 10}",
                        "MTX_WHIPADDRESS": f":{8892 + index * 10}",
                        "MTX_WHEPADDRESS": f":{8894 + index * 10}",
                        "MTX_APIADDRESS": f":{9997 + index * 10}",
                        "MTX_METRICSADDRESS": f":{9998 + index * 10}",
                        "MTX_PPROFADDRESS": f":{9999 + index * 10}",
                        "MTX_PLAYBACKADDRESS": f":{9996 + index * 10}",
                        "MTX_HLS_DISABLE": "true",
                        "MTX_WEBRTC_DISABLE": "true",
                        "MTX_SRT_DISABLE": "true",
                        "MTX_RTMP_DISABLE": "true",
                    }
                    start_container(
                        work,
                        env,
                        services,
                        containers,
                        f"rtsp-{index}",
                        "docker.io/bluenviron/mediamtx:1.15.3",
                        container_env,
                    )
                    wait_port(input_spec["port"], services)
                    clip = media_clip(input_spec.get("media", media_key))
                    services.append(
                        launch(
                            [
                                "ffmpeg",
                                "-re",
                                "-stream_loop",
                                "-1",
                                "-i",
                                str(clip),
                                "-c:v",
                                "copy",
                                "-an",
                                "-f",
                                "rtsp",
                                "-rtsp_transport",
                                "tcp",
                                f"rtsp://127.0.0.1:{input_spec['port']}/camera",
                            ],
                            SAVANT,
                            env,
                            work / f"publisher-{index}.log",
                        )
                    )
            if any(item.get("adapter") == "rtsp" for item in input_specs):
                time.sleep(3)
            for index, input_spec in enumerate(input_specs):
                adapter = input_spec.get("adapter", "media")
                source_log = work / f"source-{index}.log"
                source_env = dict(
                    env,
                    SOURCE_ID=input_spec.get("source_id", source_id),
                    ZMQ_ENDPOINT=input_spec.get(
                        "zmq_endpoint",
                        f"pub+connect:ipc://{work / 'source.ipc'}"
                        if adapter != "media" or len(input_specs) > 1
                        else f"dealer+connect:ipc://{work / 'source.ipc'}",
                    ),
                    SYNC_OUTPUT=input_spec.get("sync", "true"),
                    SHUTDOWN_TIMEOUT="5",
                    READ_METADATA=input_spec.get("read_metadata", "false"),
                )
                if adapter == "jpeg":
                    from savant.client import JpegSource, SourceBuilder

                    client = (
                        SourceBuilder()
                        .with_socket(f"pub+connect:ipc://{work / 'source.ipc'}")
                        .build()
                    )
                    client(
                        JpegSource(
                            input_spec.get("source_id", source_id),
                            str(media_clip(input_spec.get("media", media_key))),
                        ),
                        send_eos=True,
                    )
                    continue
                if adapter == "video_loop":
                    command = ["bash", str(SAVANT / "adapters/gst/sources/video_loop.sh")]
                    source_env.update(
                        LOCATION=str(media_clip(input_spec.get("media", media_key))),
                        DOWNLOAD_PATH=env["DOWNLOAD_PATH"],
                        ZMQ_ENDPOINT=input_spec.get(
                            "zmq_endpoint", f"pub+connect:ipc://{work / 'buffer.ipc'}"
                        ),
                    )
                elif adapter == "rtsp":
                    source_env["RTSP_URI"] = f"rtsp://127.0.0.1:{input_spec['port']}/camera"
                    source_env["EOS_ON_START"] = "false"
                    command = [
                        "gst-launch-1.0",
                        "-q",
                        "rtspsrc",
                        f"location={source_env['RTSP_URI']}",
                        "!",
                        "rtph264depay",
                        "!",
                        "h264parse",
                        "config-interval=-1",
                        "!",
                        "zeromq_sink",
                        f"source-id={source_env['SOURCE_ID']}",
                        f"socket={source_env['ZMQ_ENDPOINT']}",
                        "sync=true",
                        "eos-on-start=false",
                    ]
                elif adapter == "ffmpeg":
                    command = ["bash", str(SAVANT / "adapters/gst/sources/ffmpeg.sh")]
                    source_env["URI"] = input_spec["uri"]
                    source_env["FFMPEG_PARAMS"] = "input_format=mjpeg,video_size=1280x720"
                    source_env["EOS_ON_START"] = "false"
                else:
                    command = ["bash", str(SAVANT / "adapters/gst/sources/media_files.sh")]
                    clip = media_clip(input_spec.get("media", media_key))
                    if "h264_excerpt_frames" in input_spec:
                        excerpt = work / f"source-{index}-h264.mp4"
                        subprocess.run(
                            [
                                "ffmpeg",
                                "-nostdin",
                                "-v",
                                "error",
                                "-i",
                                str(clip),
                                "-frames:v",
                                str(input_spec["h264_excerpt_frames"]),
                                "-c:v",
                                "libx264",
                                "-preset",
                                "medium",
                                "-crf",
                                "18",
                                "-pix_fmt",
                                "yuv420p",
                                "-an",
                                str(excerpt),
                            ],
                            check=True,
                            timeout=60,
                        )
                        clip = excerpt
                    if input_spec.get("file_type") == "image" and clip.is_file():
                        clip = clip.parent
                    source_env.update(
                        LOCATION=str(clip),
                        FILE_TYPE=input_spec.get("file_type", "video"),
                        EOS_ON_FILE_END=input_spec.get("eos_on_file_end", "false"),
                        RECEIVE_TIMEOUT_MSECS=input_spec.get("receive_timeout_ms", "300000"),
                    )
                sources.append(launch(command, SAVANT, source_env, source_log))
            if not any(
                item.get("adapter") in ("rtsp", "ffmpeg", "video_loop") for item in input_specs
            ):
                for source in sources:
                    source_deadline = time.monotonic() + spec.get("source_timeout", 300)
                    while source.poll() is None:
                        if module.poll() is not None:
                            raise AssertionError(
                                f"module exited during source ingest with {module.returncode}"
                            )
                        if time.monotonic() >= source_deadline:
                            raise AssertionError("source exceeded its ingest timeout")
                        time.sleep(0.2)
                    if source.returncode != 0:
                        raise AssertionError(f"source exited with {source.returncode}")
        elif spec["kind"] != "embedded":
            raise AssertionError(f"no native source launcher for {spec['kind']}")
        deadline = time.monotonic() + spec.get("timeout", 300)
        frames = []
        control_started = time.monotonic()
        control = set()
        while True:
            elapsed = time.monotonic() - control_started
            if spec["kind"] == "conditional" and elapsed >= 2 and "off" not in control:
                etcd_put(f"savant/sources/{source_id}", "off")
                control.add("off")
            elif spec["kind"] == "conditional" and elapsed >= 6 and "on" not in control:
                etcd_put(f"savant/sources/{source_id}", "on")
                control.add("on")
            if spec["kind"] == "aws_kinesis" and "play" not in control:
                wait_port(kvs_api_port, services, timeout=30)
                request = urllib.request.Request(
                    f"http://127.0.0.1:{kvs_api_port}/stream/play", method="PUT", data=b""
                )
                with urllib.request.urlopen(request, timeout=10) as response:
                    if response.status != 200:
                        raise AssertionError("KVS source did not accept play control")
                control.add("play")
            latest_pts = max((frame.get("pts") or 0 for frame in frames), default=0)
            if (
                spec["kind"] == "scene_change"
                and latest_pts >= 8_000_000_000
                and "roi" not in control
            ):
                etcd_put(f"savant/roi/{source_id}", "540,100,1000,400")
                control.add("roi")
            if spec["kind"] == "telemetry" and elapsed >= 2 and "metrics" not in control:
                with urllib.request.urlopen(
                    f"http://127.0.0.1:{module_env['WEBSERVER_PORT']}/metrics", timeout=5
                ) as response:
                    (work / "metrics.txt").write_bytes(response.read())
                control.add("metrics")
            metadata = list((work / "output").glob("*/*/metadata.json"))
            frames = []
            for path in metadata:
                try:
                    frames.extend(load_frames(path))
                except (json.JSONDecodeError, AssertionError):
                    pass
            required_sources = set(spec.get("source_ids") or [])
            artifacts = output_artifacts(work)
            artifact_sources = {artifact_source(path) for path in artifacts}
            sources_done = all(
                any(
                    frame.get("source_id") == source_id and frame.get("schema") != "EndOfStream"
                    for frame in frames
                )
                or source_id in artifact_sources
                for source_id in required_sources
            )
            frame_count = (
                len(frames)
                if spec.get("labels") or spec.get("attributes") or spec.get("object_required")
                else len(frames) + len(artifacts)
            )
            objects = [
                obj
                for frame in frames
                for obj in (
                    frame.get("objects") or (frame.get("metadata") or {}).get("objects") or []
                )
                if isinstance(obj, dict)
            ]
            labels = {str(obj.get("label")) for obj in objects}
            attributes = {
                str(attr.get("name"))
                for obj in objects
                for attr in (obj.get("attributes") or [])
                if isinstance(attr, dict)
            }
            log_output = "".join(
                read_log(path)
                for path in (
                    module_log,
                    sink_log,
                    *sorted(work.glob("source-*.log")),
                    *sorted(work.glob("service-*.log")),
                    *sorted(work.glob("index-*.log")),
                )
            )
            if (work / "metrics.txt").exists():
                log_output += read_log(work / "metrics.txt")
            required_output = (
                set(spec.get("labels") or []) <= labels
                and set(spec.get("attributes") or []) <= attributes
                and set(spec.get("control_required") or []) <= control
                and all(
                    re.search(pattern, log_output, re.MULTILINE)
                    for pattern in spec.get("log_patterns") or []
                )
                and dimensions_available(spec.get("dimensions") or [], frames, artifacts)
            )
            if frame_count >= spec.get("min_frames", 1) and sources_done and required_output:
                output = "".join(
                    read_log(path)
                    for path in (
                        module_log,
                        sink_log,
                        *sorted(work.glob("source-*.log")),
                        *sorted(work.glob("service-*.log")),
                        *sorted(work.glob("index-*.log")),
                    )
                )
                if (work / "metrics.txt").exists():
                    output += read_log(work / "metrics.txt")
                stop_process(sink)
                sink = None
                frames = [
                    frame
                    for path in (work / "output").glob("*/*/metadata.json")
                    for frame in load_frames(path)
                ]
                break
            if module.poll() is not None and module.returncode != 0:
                raise AssertionError(f"module exited with {module.returncode}")
            if sink.poll() is not None and sink.returncode != 0:
                raise AssertionError(f"sink exited with {sink.returncode}")
            if time.monotonic() >= deadline:
                raise AssertionError("application did not produce its required output and EOS")
            time.sleep(0.5)
        if spec["kind"] == "aws_kinesis":
            for service in services:
                stop_process(service)
            service_output = "".join(read_log(path) for path in sorted(work.glob("service-*.log")))
            if any(
                marker in service_output
                for marker in ("double free", "free():", "heap corruption", "corruption (!")
            ):
                raise AssertionError("KVS service shutdown reported a native allocator error")
        if kvs_server is not None and (
            kvs_server.media_size("savant-sample-video") == 0
            or not kvs_server.put_finished("savant-sample-video")
        ):
            raise AssertionError("KVS producer did not complete its media upload")
        summary = validate_result(
            spec,
            True,
            output,
            {
                "frames": frames,
                "work": work,
                "control": control,
                "reference": media_clip(media_key),
            },
        )
        print(f"PASS: {spec['name']} {summary}")
        print(output)
    finally:
        for process in (*sources, *services, module, sink):
            stop_process(process)
            if process is not None:
                process._savant_compat_log.close()
        if kvs_server is not None:
            kvs_server.stop()
        if containers:
            subprocess.run(
                [os.environ.get("SAVANT_COMPAT_CONTAINER_CLI", "podman"), "rm", "-f", *containers],
                check=False,
                capture_output=True,
            )


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--variant", required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args()
    catalog = json.loads((ROOT / "tests/fixtures/savant_compat/catalog.json").read_text())
    spec = dict(catalog["variants"][args.variant], name=args.variant)
    if spec.get("unsupported"):
        raise RuntimeError(spec["reason"])
    work = Path(tempfile.mkdtemp(prefix=f"savant_compat-{args.variant}-"))
    try:
        run_module(spec, work, args.build.resolve())
    except Exception:
        print(f"workdir kept at {work}", file=sys.stderr)
        for path in sorted(work.glob("*.log")):
            text = read_log(path)
            if text:
                print(f"--- {path.name} ---\n{text}", file=sys.stderr)
        raise
    else:
        if not args.keep:
            for path in sorted(work.rglob("*"), reverse=True):
                path.unlink() if path.is_file() or path.is_symlink() or path.is_socket() else path.rmdir()
            work.rmdir()
        else:
            print(f"workdir kept at {work}")


if __name__ == "__main__":
    main()
