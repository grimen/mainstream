#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Drive both ends of NVIDIA's unmodified UCX sample over TCP loopback."""

import ctypes.util
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import wave
from pathlib import Path

MODE, APP, PLUGIN_DIR, META_LIB = sys.argv[1:]
FRAMES = 12
WIDTH, HEIGHT = 320, 240


def fail(reason, *logs):
    for log in logs:
        print(log, file=sys.stderr)
    raise SystemExit("FAIL: " + reason)


def skip(reason):
    print("SKIP: " + reason)
    raise SystemExit(0)


def gst(*args, env, timeout=20):
    return subprocess.run(
        ["gst-launch-1.0", *args],
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
    )


def frame_count(path, env):
    result = gst(
        "-v",
        "filesrc",
        f"location={path}",
        "!",
        "qtdemux",
        "!",
        "h264parse",
        "!",
        "avdec_h264",
        "!",
        "identity",
        "silent=false",
        "!",
        "fakesink",
        env=env,
    )
    if result.returncode:
        fail("output MP4 cannot demux and decode", result.stdout)
    return len(re.findall(r"last-message = chain", result.stdout))


if not Path(APP).is_file():
    fail("sample executable missing")
if not ctypes.util.find_library("ucp") and not os.getenv("MAINSTREAM_UCX_TEST_FALLBACK"):
    skip("libucx is unavailable; UCX TCP sample not exercised")
for cmd in ("gst-launch-1.0", "gst-inspect-1.0"):
    if not shutil.which(cmd):
        skip(f"{cmd} is unavailable")
env = os.environ.copy()
env["GST_PLUGIN_PATH"] = PLUGIN_DIR + os.pathsep + env.get("GST_PLUGIN_PATH", "")
env["UCX_TLS"] = "tcp"
env["MAINSTREAM_UCX_REQUIRE_UCX"] = "1"
env["USE_NEW_NVSTREAMMUX"] = "yes"
env["MAINSTREAM_CPU_NVMM_ALIAS"] = "1"
if MODE == "2":
    env.pop("MAINSTREAM_CPU_NVMM_ALIAS")
required = (
    [
        "nvdsucxserversink",
        "nvdsucxclientsrc",
        "nvvideoconvert",
        "nvv4l2h264enc",
        "h264parse",
        "qtmux",
        "x264enc",
        "avdec_h264",
        "qtdemux",
    ]
    if MODE == "1"
    else (
        [
            "nvdsucxserversrc",
            "nvdsucxclientsink",
            "nvdsmetainsert",
            "nvdsmetaextract",
            "nvv4l2decoder",
            "nvstreammux",
            "nvdsosd",
            "nvv4l2h264enc",
            "nvinfer",
            "x264enc",
            "avdec_h264",
            "qtdemux",
            "h264parse",
            "qtmux",
        ]
        if MODE == "2"
        else [
            "nvdsucxserversink",
            "nvdsucxclientsrc",
            "nvdsmetainsert",
            "nvdsmetaextract",
            "nvstreammux",
            "nvstreamdemux",
            "wavenc",
            "audiobuffersplit",
        ]
    )
)
missing = [
    name
    for name in required
    if subprocess.run(
        ["gst-inspect-1.0", name], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
    ).returncode
]
if missing:
    skip("optional GStreamer elements absent: " + ", ".join(missing))

with tempfile.TemporaryDirectory(prefix=f"ucx-sample-{MODE}-") as tmp:
    tmp = Path(tmp)
    env["MAINSTREAM_UCX_META_LOG"] = str(tmp / "metadata.log")
    if MODE == "3":
        env["MAINSTREAM_UCX_AUDIO_META"] = "1"
    if MODE in ("1", "2"):
        inp = tmp / "input.mp4"
        generated = gst(
            "-q",
            "videotestsrc",
            f"num-buffers={FRAMES}",
            "pattern=ball",
            "!",
            f"video/x-raw,width={1280 if MODE == '2' else WIDTH},"
            f"height={720 if MODE == '2' else HEIGHT},framerate=30/1",
            "!",
            "videoconvert",
            "!",
            "video/x-raw,format=I420",
            "!",
            "x264enc",
            "tune=zerolatency",
            "speed-preset=ultrafast",
            "bframes=0",
            "key-int-max=12",
            "!",
            "h264parse",
            "!",
            "qtmux",
            "!",
            "filesink",
            f"location={inp}",
            env=env,
        )
        if generated.returncode or not inp.is_file():
            fail("could not generate input MP4", generated.stdout)
        output = tmp / "output.mp4"
    else:
        inp = tmp / "input.wav"
        generated = gst(
            "-q",
            "audiotestsrc",
            "num-buffers=100",
            "samplesperbuffer=480",
            "!",
            "audio/x-raw,format=S16LE,rate=48000,channels=1",
            "!",
            "wavenc",
            "!",
            "filesink",
            f"location={inp}",
            env=env,
        )
        if generated.returncode or not inp.is_file():
            fail("could not generate input WAV", generated.stdout)
        output = tmp / "output.wav"
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = str(s.getsockname()[1])
    if MODE == "1":
        server_args = ["-t", MODE, "-s", "127.0.0.1", port, str(WIDTH), str(HEIGHT), inp.as_uri()]
        client_args = ["-t", MODE, "-c", "127.0.0.1", port, str(WIDTH), str(HEIGHT), str(output)]
    elif MODE == "2":
        config = tmp / "infer.txt"
        config.write_text(
            "[property]\ngpu-id=0\nnet-scale-factor=1\nmodel-file=/missing/ucx-model.onnx\n"
            "batch-size=1\nnetwork-type=0\nnum-detected-classes=1\n"
        )
        server_args = ["-t", MODE, "-s", "127.0.0.1", port, "1280", "720", META_LIB, str(output)]
        client_args = ["-t", MODE, "-c", "127.0.0.1", port, str(config), META_LIB, str(inp)]
    else:
        server_args = ["-t", MODE, "-s", "127.0.0.1", port, META_LIB, inp.as_uri()]
        client_args = ["-t", MODE, "-c", "127.0.0.1", port, META_LIB, str(output)]
    server = subprocess.Popen(
        [APP, *server_args], env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT
    )
    try:
        time.sleep(0.8)
        client = subprocess.Popen(
            [APP, *client_args],
            env=env,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        try:
            client_log, _ = client.communicate(timeout=35)
            server_log, _ = server.communicate(timeout=35)
        except subprocess.TimeoutExpired:
            client.kill()
            server.kill()
            meta = (tmp / "metadata.log").read_text() if (tmp / "metadata.log").exists() else ""
            fail(
                f"server or client timed out; output_bytes={output.stat().st_size if output.exists() else 0}",
                "CLIENT:\n" + client.communicate()[0],
                "SERVER:\n" + server.communicate()[0],
                meta,
            )
    finally:
        if server.poll() is None:
            server.kill()
            server.communicate()
    if client.returncode != 0 or server.returncode != 0:
        fail(
            f"process exit codes were client={client.returncode} server={server.returncode}",
            client_log,
            server_log,
        )
    if "ERROR from element" in client_log or "ERROR from element" in server_log:
        fail("pipeline reported an error", client_log, server_log)
    if "End of stream" not in client_log or "End of stream" not in server_log:
        fail("both processes must reach EOS", client_log, server_log)
    if not output.is_file() or output.stat().st_size == 0:
        fail("client output file is empty or missing", client_log, server_log)
    if MODE in ("1", "2"):
        actual = frame_count(output, env)
        if actual != FRAMES:
            fail(f"output has {actual} decoded frames, expected {FRAMES}", client_log, server_log)
    else:
        with wave.open(str(output), "rb") as wav:
            duration = wav.getnframes() / wav.getframerate()
        if abs(duration - 1.0) > 0.05:
            fail(f"audio duration {duration:.3f}s differs from 1.0s", client_log, server_log)
        path = tmp / "metadata.log"
        lines = path.read_text().splitlines() if path.exists() else []
        inserted = [line.split() for line in lines if line.startswith("audio-insert ")]
        extracted = [line.split() for line in lines if line.startswith("audio-extract ")]
        if (
            not inserted
            or len(inserted) != len(extracted)
            or any(row[2] != "1" for row in extracted)
        ):
            fail("audio metadata marker did not survive UCX", *lines)
    if MODE == "2":
        path = tmp / "metadata.log"
        lines = path.read_text().splitlines() if path.exists() else []
        inserted = [line.split() for line in lines if line.startswith("insert ")]
        extracted = [line.split() for line in lines if line.startswith("extract ")]
        if len(inserted) != FRAMES or len(extracted) != FRAMES:
            fail(
                f"metadata counts differ: inserted={len(inserted)}, extracted={len(extracted)}",
                *lines,
            )
        if sorted(inserted[i][1] for i in range(FRAMES)) != sorted(
            extracted[i][1] for i in range(FRAMES)
        ):
            fail("extracted frame numbers differ from inserted frame numbers", *lines)
        if any(row[2] != "1" for row in extracted):
            fail("serialized object metadata missing after extraction", *lines)
    print(f"PASS: unmodified UCX sample mode {MODE} reached EOS and preserved output")
