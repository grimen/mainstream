# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Parse generated H.264 fixtures and inspect pixel format when ffprobe is installed."""

import json
import os
import pathlib
import shutil
import subprocess
import tempfile

from run_pyds_upstream_samples import configure_decoder_env, generate_clip


def assert_gstreamer_h264(clip, env, *, mp4):
    pipeline = ["gst-launch-1.0", "-q", "filesrc", f"location={clip}", "!"]
    if mp4:
        pipeline += ["qtdemux", "!"]
    pipeline += ["h264parse", "!", "fakesink"]
    subprocess.run(pipeline, env=env, check=True, text=True, capture_output=True, timeout=30)


def main():
    with tempfile.TemporaryDirectory(prefix="pyds-media-contract-") as tmp:
        work = pathlib.Path(tmp)
        env = dict(os.environ, GST_PLUGIN_PATH="", GST_REGISTRY=str(work / "registry.bin"))
        configure_decoder_env(env, amd=False)
        ffprobe = shutil.which("ffprobe")
        for mp4 in (False, True):
            clip = generate_clip(work, env, mp4=mp4, frames=4)
            assert_gstreamer_h264(clip, env, mp4=mp4)
            if ffprobe:
                result = subprocess.run(
                    [
                        ffprobe,
                        "-v",
                        "error",
                        "-select_streams",
                        "v:0",
                        "-show_entries",
                        "stream=codec_name,pix_fmt,bits_per_raw_sample",
                        "-of",
                        "json",
                        str(clip),
                    ],
                    check=True,
                    text=True,
                    capture_output=True,
                )
                stream = json.loads(result.stdout)["streams"][0]
                assert stream["codec_name"] == "h264", stream
                assert stream["pix_fmt"] == "yuv420p", stream
                assert stream.get("bits_per_raw_sample", "8") in ("8", "N/A"), stream
        output = work / "fallback.mp4"
        subprocess.run(
            [
                "gst-launch-1.0",
                "-q",
                "videotestsrc",
                "num-buffers=4",
                "!",
                "video/x-raw,format=I420,width=320,height=240,framerate=15/1",
                "!",
                "x264enc",
                "tune=zerolatency",
                "speed-preset=ultrafast",
                "bframes=0",
                "!",
                "h264parse",
                "!",
                "qtmux",
                "!",
                "filesink",
                f"location={output}",
            ],
            cwd=work,
            env=env,
            check=True,
            text=True,
            capture_output=True,
            timeout=30,
        )
        assert output.stat().st_size > 0
        assert_gstreamer_h264(output, env, mp4=True)
        if ffprobe:
            probe = subprocess.run(
                [
                    ffprobe,
                    "-v",
                    "error",
                    "-show_entries",
                    "stream=codec_name",
                    "-of",
                    "json",
                    str(output),
                ],
                check=True,
                text=True,
                capture_output=True,
            )
            assert json.loads(probe.stdout)["streams"][0]["codec_name"] == "h264"
    print("raw and MP4 H.264 fixtures parse; qtmux fallback produces MP4")


if __name__ == "__main__":
    main()
