#!/usr/bin/env python3
"""Drive the smart-record sample through local RTSP and finalized recording.

A finite generated stream gives the sample time to record and finalize its MP4.
After the recording callback, SIGINT waits for recorder reset and stops playback.
"""

# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path


def skip(message):
    print(f"SKIP: {message}", flush=True)
    return 0


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def main():
    if len(sys.argv) != 3:
        raise ValueError("usage: run_deepstream_testsr.py APP SAMPLE_DIR")
    app, sample_dir = sys.argv[1:]
    require(Path(app).is_file(), f"missing sample binary: {app}")
    try:
        import gi

        gi.require_version("Gst", "1.0")
        gi.require_version("GstPbutils", "1.0")
        gi.require_version("GstRtspServer", "1.0")
        gi.require_version("GstRtsp", "1.0")
        from gi.repository import GLib, Gst, GstPbutils, GstRtsp, GstRtspServer
    except (ImportError, ValueError) as exc:
        return skip(f"gst-rtsp-server GI bindings unavailable: {exc}")

    Gst.init(None)
    for factory in (
        "videotestsrc",
        "x264enc",
        "rtph264pay",
        "rtspsrc",
        "rtph264depay",
        "h264parse",
        "qtdemux",
        "nvv4l2decoder",
        "nvstreammux",
        "nvinfer",
        "nvvideoconvert",
        "nvdsosd",
        "fakesink",
    ):
        if Gst.ElementFactory.find(factory) is None:
            if factory.startswith("nv"):
                raise AssertionError(f"built mainstream plugin missing: {factory}")
            return skip(f"optional GStreamer element unavailable: {factory}")

    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    server = GstRtspServer.RTSPServer.new()
    server.set_address("127.0.0.1")
    server.set_service(str(port))
    video_launch = (
        "( videotestsrc is-live=true num-buffers=540 pattern=ball ! "
        "video/x-raw,format=I420,width=640,height=360,framerate=30/1 ! "
        "x264enc tune=zerolatency speed-preset=ultrafast bframes=0 "
        "key-int-max=15 ! rtph264pay name=pay0 pt=96 )"
    )
    audio_encoder = next(
        (
            name
            for name in ("avenc_aac", "faac", "fdkaacenc", "voaacenc")
            if Gst.ElementFactory.find(name) is not None
        ),
        None,
    )
    require(audio_encoder is not None, "AAC encoder missing for default audio/video test")
    av_launch = video_launch[:-2] + (
        " audiotestsrc is-live=true wave=sine ! "
        "audio/x-raw,rate=48000,channels=1 ! "
        f"{audio_encoder} ! rtpmp4gpay name=pay1 pt=97 )"
    )
    for mount, launch in (("video", video_launch), ("av", av_launch)):
        factory = GstRtspServer.RTSPMediaFactory.new()
        factory.set_shared(False)
        factory.set_eos_shutdown(True)
        factory.set_protocols(GstRtsp.RTSPLowerTrans.TCP)
        factory.set_launch(launch)
        server.get_mount_points().add_factory(f"/{mount}", factory)
    loop = GLib.MainLoop()
    source_id = server.attach(None)
    require(source_id != 0, "could not start local RTSP server")
    thread = threading.Thread(target=loop.run, daemon=True)
    thread.start()

    try:
        for mount, mode in (("video", 1), ("av", 0)):
            with tempfile.TemporaryDirectory(prefix=f"deepstream-testsr-{mount}-") as tmp:
                work = Path(tmp)
                shutil.copy2(Path(sample_dir) / "dstestsr_pgie_config.yml", work)
                uri = f"rtsp://127.0.0.1:{port}/{mount}"
                command = [app, uri, "--bbox-enable=0", "--sink-type=1", f"--sr-mode={mode}"]
                env = os.environ.copy()
                env["HOME"] = str(work)
                env["XDG_CACHE_HOME"] = str(work / ".cache")
                proc = subprocess.Popen(
                    command,
                    cwd=work,
                    env=env,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                    start_new_session=True,
                )
                lines = []
                reader = threading.Thread(target=lambda: lines.extend(proc.stdout), daemon=True)
                reader.start()
                callback_log = work / "smart_record.log"
                try:
                    deadline = time.monotonic() + 27
                    while (
                        not callback_log.exists() or callback_log.stat().st_size == 0
                    ) and time.monotonic() < deadline:
                        if proc.poll() is not None:
                            break
                        time.sleep(0.1)
                    require(
                        callback_log.exists() and callback_log.stat().st_size > 0,
                        f"recording callback absent; output:\n{''.join(lines)}",
                    )
                    # The RTSP control connection stays open after the finite source
                    # ends. Stop playback once the recorder has finalized its MP4.
                    proc.send_signal(signal.SIGINT)
                    try:
                        proc.wait(timeout=12)
                    except subprocess.TimeoutExpired as exc:
                        raise AssertionError(
                            "sample timed out after SIGINT shutdown request; output:\n"
                            + "".join(lines)
                        ) from exc
                finally:
                    if proc.poll() is None:
                        proc.kill()
                        proc.wait(timeout=2)
                    reader.join(timeout=2)
                output = "".join(lines)
                print(output, flush=True)
                require(proc.returncode == 0, f"sample exited {proc.returncode}")
                require("Recording started.." in output, "record start event absent")
                require("Recording done." in output, "record stop event absent")
                require("Unable to start recording" not in output, "NvDsSRStart failed")
                require("Unable to stop recording" not in output, "NvDsSRStop failed")
                require("ERROR from element" not in output, "GStreamer pipeline error")
                require(
                    "SIGINT: recording finalized; stopping live pipeline" in output,
                    "sample did not finish recorder shutdown",
                )

                require(callback_log.is_file(), "recording callback log absent")
                recordings = sorted(work.glob("*.mp4"))
                require(recordings, "recorded MP4 absent")
                print(f"callback: {callback_log.read_text().strip()}", flush=True)
                discoverer = GstPbutils.Discoverer.new(5 * Gst.SECOND)
                durations = []
                audio_streams = []
                for recording in recordings:
                    size = recording.stat().st_size
                    with recording.open("rb") as stream:
                        header = stream.read(32).hex()
                    print(
                        f"recording {recording.name}: {size} bytes; header={header}",
                        flush=True,
                    )
                    require(size > 0, f"empty MP4: {recording.name}")
                    info = discoverer.discover_uri(recording.as_uri())
                    require(
                        info.get_result() == GstPbutils.DiscovererResult.OK,
                        f"MP4 demux failed: {recording.name}: {info.get_result().value_nick}",
                    )
                    durations.append(info.get_duration())
                    audio_streams.extend(info.get_audio_streams())
                require(
                    any(duration > 0 for duration in durations), f"MP4 duration zero: {durations}"
                )
                if mode == 0:
                    require(audio_streams, "default mode MP4 has no audio stream")
                print(
                    f"deepstream-testsr {mount}: finalized; {len(recordings)} MP4; "
                    f"duration={max(durations) / Gst.SECOND:.2f}s",
                    flush=True,
                )
    finally:
        loop.quit()
        thread.join(timeout=2)
        GLib.Source.remove(source_id)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"FAIL: {exc}", file=sys.stderr, flush=True)
        sys.exit(1)
