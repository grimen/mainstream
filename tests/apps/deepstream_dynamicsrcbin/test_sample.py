#!/usr/bin/env python3
"""Run the sample against two distinct generated H.264 clips and check its CLI contract."""

import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

CURRENT_VIDEO = "/opt/nvidia/deepstream/deepstream/samples/streams/sample_1080p_h264.mp4"


def current_upstream_contract(app: str) -> int:
    if not Path(CURRENT_VIDEO).is_file():
        print(f"SKIP upstream sample video unavailable: {CURRENT_VIDEO}")
        return 0
    try:
        proc = subprocess.run([app], capture_output=True, text=True, timeout=30, check=False)
    except subprocess.TimeoutExpired:
        print("FAIL current upstream sample timed out before EOS")
        return 1
    output = proc.stdout + proc.stderr
    print(output, end="")
    if proc.returncode:
        print(f"FAIL current upstream sample returned {proc.returncode}")
        return 1
    if "ERROR from element" in output or "Failed to" in output:
        print("FAIL current upstream sample reported a pipeline error")
        return 1
    if re.findall(r"^Current ID: (\d+)$", output, re.M) != ["0", "1"]:
        print("FAIL initial dynamic sources 0 and 1 were not added")
        return 1
    emitted = re.findall(r"^Thread: Emitted signal for ID: (\d+), File: (.+)$", output, re.M)
    if emitted != [("0", CURRENT_VIDEO), ("1", CURRENT_VIDEO)]:
        print(f"FAIL dynamic source signals {emitted!r}")
        return 1
    if re.findall(r"^Source change event received for source ID: (\d+)$", output, re.M) != [
        "0",
        "1",
        "0",
        "1",
    ]:
        print("FAIL dynamic source change events were not received in order")
        return 1
    frames = {0: [], 1: []}
    sequence = []
    for frame, source in re.findall(
        r"^Frame Number: (\d+), Current Source ID: (-?\d+)$", output, re.M
    ):
        source_id = int(source)
        if source_id not in frames:
            print(f"FAIL unexpected frame source ID {source_id}")
            return 1
        sequence.append(source_id)
        frames[source_id].append(int(frame))
    if sequence != [0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1]:
        print(f"FAIL source frame order changed: {sequence!r}")
        return 1
    for source_id, values in frames.items():
        if values != [1, 2, 3, 4, 1, 2, 3, 4]:
            print(f"FAIL non-monotonic frames for source {source_id}: {values!r}")
            return 1
    if "End of stream" not in output:
        print("FAIL EOS missing")
        return 1
    print(f"PASS current upstream dynamic sources, frames {tuple(map(len, frames.values()))}, EOS")
    return 0


def main(app: str) -> int:
    if "sample_1080p_h264.mp4" in Path(app).read_bytes().decode("utf-8", errors="ignore"):
        return current_upstream_contract(app)
    if not shutil.which("gst-inspect-1.0") or not shutil.which("gst-launch-1.0"):
        print("SKIP GStreamer tools unavailable")
        return 0
    required = [
        "nvdsdynamicsrcbin",
        "videotestsrc",
        "x264enc",
        "h264parse",
        "mp4mux",
        "parsebin",
        "uridecodebin",
        "fakesink",
    ]
    missing = [
        name
        for name in required
        if subprocess.run(
            ["gst-inspect-1.0", name],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        ).returncode
    ]
    if missing:
        print("SKIP GStreamer factories unavailable: " + ", ".join(missing))
        return 0
    if not any(
        subprocess.run(
            ["gst-inspect-1.0", decoder],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        ).returncode
        == 0
        for decoder in ("avdec_h264", "openh264dec")
    ):
        print("SKIP H.264 decoder unavailable")
        return 0

    with tempfile.TemporaryDirectory(prefix="dynamicsrcbin-app-") as tmp:
        clips = [str(Path(tmp) / f"clip-{i}.mp4") for i in range(2)]
        for i, clip in enumerate(clips):
            generated = subprocess.run(
                [
                    "gst-launch-1.0",
                    "-q",
                    "videotestsrc",
                    f"num-buffers={30 + i * 15}",
                    f"pattern={i}",
                    "!",
                    "video/x-raw,format=I420,width=160,height=120,framerate=30/1",
                    "!",
                    "x264enc",
                    "tune=zerolatency",
                    "speed-preset=ultrafast",
                    "bframes=0",
                    "key-int-max=15",
                    "!",
                    "h264parse",
                    "!",
                    "mp4mux",
                    "!",
                    "filesink",
                    f"location={clip}",
                ],
                capture_output=True,
                text=True,
                timeout=20,
                check=False,
            )
            if generated.returncode or not Path(clip).is_file() or not Path(clip).stat().st_size:
                print(generated.stdout + generated.stderr)
                print(f"FAIL cannot generate clip {i}")
                return 1
        try:
            proc = subprocess.run(
                [app, *clips],
                capture_output=True,
                text=True,
                timeout=30,
                check=False,
                env=os.environ.copy(),
            )
        except subprocess.TimeoutExpired:
            print("FAIL sample timed out before EOS")
            return 1
        output = proc.stdout + proc.stderr
        print(output, end="")
        if proc.returncode:
            print(f"FAIL sample returned {proc.returncode}")
            return 1
        if (
            "ERROR from element" in output
            or "Failed to" in output
            or "Source property mismatch" in output
        ):
            print("FAIL sample reported a pipeline error")
            return 1
        playing = re.findall(r"^Playing next file: (.+)$", output, re.M)
        if playing != clips:
            print(f"FAIL played files {playing!r}; expected {clips!r}")
            return 1
        current = [
            (int(source), path)
            for source, path in re.findall(r"^Current ID: (\d+), Current File: (.+)$", output, re.M)
        ]
        if current != list(enumerate(clips)):
            print(f"FAIL current source reports {current!r}; expected {list(enumerate(clips))!r}")
            return 1
        starts = [
            int(x)
            for x in re.findall(
                r"^Source change event received for source ID: (\d+)$", output, re.M
            )
        ]
        if starts != [0, 1]:
            print(f"FAIL source IDs {starts!r}; expected [0, 1]")
            return 1
        frames = {0: [], 1: []}
        source_sequence = []
        for frame, source in re.findall(
            r"^Frame Number: (\d+), Current Source ID: (-?\d+)$", output, re.M
        ):
            source_id = int(source)
            if source_id not in frames:
                print(f"FAIL unexpected frame source ID {source_id}")
                return 1
            source_sequence.append(source_id)
            frames[source_id].append(int(frame))
        if source_sequence != sorted(source_sequence):
            print(f"FAIL source frame order changed: {source_sequence!r}")
            return 1
        for source_id, values in frames.items():
            expected = list(range(1, 30 + source_id * 15 + 1))
            if values != expected:
                print(f"FAIL non-monotonic or missing frames for source {source_id}: {values!r}")
                return 1
        eos = output.find("End of stream")
        last_frame = output.rfind("Frame Number:")
        if eos < 0 or eos < last_frame:
            print("FAIL EOS missing or preceded the last source frame")
            return 1
        print(
            f"PASS played both clips in order, source IDs [0, 1], frames {tuple(map(len, frames.values()))}, EOS"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1]))
