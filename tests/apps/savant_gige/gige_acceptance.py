# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import json
import os
import re
import subprocess
import sys
import time

import run_acceptance as common


def run_gige(spec, work, build):
    print("GIGE: preparing runtime", flush=True)
    env = common.environment(work, build)
    print("GIGE: runtime ready", flush=True)
    processes = []
    stopped_processes = set()
    services = []
    containers = []
    cli = os.environ.get("SAVANT_COMPAT_CONTAINER_CLI", "podman")
    image = "ghcr.io/insight-platform/savant-adapters-gstreamer:latest"

    def container(command, name, log):
        process = common.launch(command, common.SAVANT, env, work / log)
        processes.append(process)
        containers.append(name)
        return process

    def stop_container(process, name):
        common.stop_process(process)
        subprocess.run([cli, "rm", "-f", name], check=False, capture_output=True)
        stopped_processes.add(process)

    try:
        rtsp_port = common.free_port()
        rtp_port = common.free_port()
        if rtp_port % 2:
            rtp_port += 1
        rtcp_port = rtp_port + 1
        print(f"GIGE: starting RTSP service on {rtsp_port}", flush=True)
        common.start_container(
            work,
            env,
            services,
            containers,
            "gige-rtsp",
            "docker.io/bluenviron/mediamtx:1.15.3",
            {
                "MTX_RTSPADDRESS": f":{rtsp_port}",
                "MTX_RTPADDRESS": f":{rtp_port}",
                "MTX_RTCPADDRESS": f":{rtcp_port}",
                "MTX_RTMP": "no",
                "MTX_HLS": "no",
                "MTX_WEBRTC": "no",
                "MTX_SRT": "no",
            },
        )
        common.wait_port(rtsp_port, services)
        processes.append(
            common.launch(
                [sys.executable, "-m", "adapters.ds.sinks.always_on_rtsp"],
                common.SAVANT,
                dict(
                    env,
                    ZMQ_ENDPOINT=f"sub+bind:ipc://{work / 'video.ipc'}",
                    SOURCE_IDS="gige-raw,gige-encoded",
                    FRAMERATE="20/1",
                    STUB_FILE_LOCATION=str(
                        common.SAVANT / "samples/assets/stub_imgs/smpte100_1280x720.jpeg"
                    ),
                    DEV_MODE="False",
                    RTSP_URI=f"rtsp://127.0.0.1:{rtsp_port}/stream",
                    API_PORT=str(common.free_port()),
                ),
                work / "always-on-sink.log",
            )
        )
        time.sleep(2)

        def start_camera(suffix):
            camera_name = f"savant_compat-{os.getpid()}-gige-camera-{suffix}"
            return container(
                [
                    cli,
                    "run",
                    "--rm",
                    "--name",
                    camera_name,
                    "--network",
                    "host",
                    "--entrypoint",
                    "arv-fake-gv-camera-0.8",
                    image,
                    "-i",
                    "127.0.0.1",
                    "-s",
                    f"Camera-{suffix.title()}",
                ],
                camera_name,
                f"camera-{suffix}.log",
            )

        def start_source(suffix, encoded):
            name = f"savant_compat-{os.getpid()}-gige-source-{suffix}"
            return container(
                [
                    cli,
                    "run",
                    "--rm",
                    "--name",
                    name,
                    "--network",
                    "host",
                    "-v",
                    f"{work}:/tmp/zmq-sockets:rw",
                    "-e",
                    f"CAMERA_NAME=Aravis-Fake-Camera-{suffix.title()}",
                    "-e",
                    "FRAMERATE=20/1",
                    "-e",
                    f"ENCODE={'True' if encoded else 'False'}",
                    "-e",
                    "ZMQ_ENDPOINT=pub+connect:ipc:///tmp/zmq-sockets/video.ipc",
                    "-e",
                    f"SOURCE_ID=gige-{suffix}",
                    "-e",
                    "SYNC_OUTPUT=True",
                    "-e",
                    "FPS_PERIOD_SECONDS=1",
                    "--entrypoint",
                    "/opt/savant/adapters/gst/sources/gige_cam.sh",
                    image,
                ],
                name,
                f"source-{suffix}.log",
            )

        def decode(uri, count):
            return subprocess.run(
                [
                    "ffmpeg",
                    "-v",
                    "info",
                    "-rtsp_transport",
                    "tcp",
                    "-i",
                    uri,
                    "-frames:v",
                    str(count),
                    "-f",
                    "rawvideo",
                    "-pix_fmt",
                    "rgb24",
                    "-",
                ],
                check=False,
                capture_output=True,
                timeout=45,
            )

        frame_size = 1280 * 720 * 3
        frames = []
        for source_id in ("gige-raw", "gige-encoded"):
            suffix = source_id.removeprefix("gige-")
            uri = f"rtsp://127.0.0.1:{rtsp_port}/stream/{source_id}"
            baseline_deadline = time.monotonic() + 60
            while True:
                baseline = decode(uri, 1)
                if baseline.returncode == 0 and len(baseline.stdout) == frame_size:
                    break
                if time.monotonic() >= baseline_deadline:
                    raise AssertionError(f"{source_id} pre-input RTSP stub did not decode")
                time.sleep(1)
            (work / f"baseline-{source_id}.log").write_bytes(baseline.stderr)
            camera_process = start_camera(suffix)
            time.sleep(3)
            source_process = start_source(suffix, source_id == "gige-encoded")
            deadline = time.monotonic() + 180
            while True:
                source_log = common.read_log(work / f"source-{suffix}.log")
                sink_log = common.read_log(work / "always-on-sink.log")
                input_caps = "video/x-h265" if suffix == "encoded" else "format=(string)RGBA"
                sink_received_camera = any(
                    f"Source {source_id}. Added pad" in line and input_caps in line
                    for line in sink_log.splitlines()
                )
                if "Processed " not in source_log or not sink_received_camera:
                    if time.monotonic() >= deadline:
                        raise AssertionError(f"{source_id} camera frames did not reach the sink")
                    time.sleep(1)
                    continue
                probe = subprocess.run(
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
                        uri,
                    ],
                    check=False,
                    capture_output=True,
                    text=True,
                    timeout=15,
                )
                if probe.returncode == 0 and "codec_name" in probe.stdout:
                    break
                if any(
                    process not in stopped_processes
                    and process.poll() is not None
                    and process.returncode != 0
                    for process in (*processes, *services)
                ):
                    raise AssertionError(f"GigE component failed before {source_id} probe")
                if time.monotonic() >= deadline:
                    raise AssertionError(f"{source_id} RTSP output did not become available")
                time.sleep(2)
            (work / f"probe-{source_id}.json").write_text(probe.stdout)
            stream = json.loads(probe.stdout)["streams"][0]
            actual_stream = (
                stream.get("codec_name"),
                stream.get("width"),
                stream.get("height"),
            )
            if actual_stream != ("h264", 1280, 720):
                raise AssertionError(f"{source_id} unexpected RTSP stream: {actual_stream}")
            frames.append(
                {
                    "source_id": source_id,
                    "width": stream["width"],
                    "height": stream["height"],
                    "metadata": {"objects": []},
                }
            )
            decoded = decode(uri, 8)
            decode_log = decoded.stderr.decode(errors="replace")
            (work / f"decode-{source_id}.log").write_text(decode_log)
            decoded_frames = re.findall(r"frame=\s*(\d+)", decode_log)
            if (
                decoded.returncode != 0
                or not decoded_frames
                or int(decoded_frames[-1]) != 8
                or len(decoded.stdout) != 8 * frame_size
            ):
                raise AssertionError(f"{source_id} output failed to decode eight frames")
            differences = [
                sum(
                    abs(before - after)
                    for before, after in zip(
                        baseline.stdout, decoded.stdout[offset : offset + frame_size]
                    )
                )
                / frame_size
                for offset in range(0, len(decoded.stdout), frame_size)
            ]
            (work / f"image-diff-{source_id}.json").write_text(
                json.dumps({"mean_absolute_difference": differences})
            )
            if min(differences) < 10:
                raise AssertionError(f"{source_id} output contains a pre-input stub frame")
            expected_camera = f"device serial number = Camera-{suffix.title()}"
            if expected_camera not in " ".join(source_log.split()):
                raise AssertionError(f"{source_id} adapter selected the wrong fake camera")
            stop_container(source_process, f"savant_compat-{os.getpid()}-gige-source-{suffix}")
            stop_container(camera_process, f"savant_compat-{os.getpid()}-gige-camera-{suffix}")

        output = "".join(common.read_log(path) for path in sorted(work.glob("*.log")))
        output += "".join(path.read_text() for path in sorted(work.glob("probe-*.json")))
        for process in processes:
            if (
                process not in stopped_processes
                and process.poll() is not None
                and process.returncode != 0
            ):
                raise AssertionError("a GigE source or sink process failed")
        for marker in (
            "Failed to start camera",
            "No camera found",
            "Failed to get camera resolution",
        ):
            if marker in output:
                raise AssertionError(f"GigE input failed: {marker}")
        summary = common.validate_result(spec, True, output, {"frames": frames, "work": work})
        print(f"PASS: {spec['name']} {summary}")
        print(output)
    finally:
        for process in (*processes, *services):
            common.stop_process(process)
            if process is not None:
                process._savant_compat_log.close()
        if containers:
            subprocess.run([cli, "rm", "-f", *containers], check=False, capture_output=True)
