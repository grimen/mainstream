# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

from pathlib import Path

from .project import Project
from .runtime import Runtime, migraphx_library
from .util import CliError, run_command


def _encode_clip(project: Project, runtime: Runtime) -> None:
    assets = project.root / "assets"
    assets.mkdir(exist_ok=True)
    if project.template == "detect":
        output = assets / "person.h264"
        source = [
            "filesrc",
            f"location={assets / 'person.jpg'}",
            "!",
            "jpegdec",
            "!",
            "imagefreeze",
            "num-buffers=12",
        ]
    else:
        output = assets / "demo.h264"
        source = [
            "videotestsrc",
            "num-buffers=300",
            "pattern=ball",
            "!",
            "video/x-raw,format=I420,width=640,height=360,framerate=30/1",
        ]
    if output.exists() and output.stat().st_size > 0:
        return
    args = [
        "gst-launch-1.0",
        "-q",
        *source,
        "!",
        "videoconvert",
        "!",
        "video/x-raw,format=I420,framerate=30/1",
        "!",
        "x264enc",
        "tune=zerolatency",
        "speed-preset=ultrafast",
        "byte-stream=true",
        "bframes=0",
        "key-int-max=15",
        "!",
        "h264parse",
        "!",
        "video/x-h264,stream-format=byte-stream",
        "!",
        "filesink",
        f"location={output}",
    ]
    result = run_command(args, env=runtime.environment(), timeout=120)
    if result.returncode != 0 or not output.exists() or output.stat().st_size == 0:
        output.unlink(missing_ok=True)
        raise CliError("Could not prepare the demo H.264 clip:\n" + result.output[-5000:])


def prepare_assets(project: Project, runtime: Runtime) -> None:
    if project.template not in ("detect", "video"):
        return
    if project.template == "detect":
        if not Path("/dev/kfd").exists() or not migraphx_library():
            raise CliError(
                "Real detection requires /dev/kfd and MIGraphX. Run `mainstream diagnose .`, "
                "or use `mainstream create video-demo --template video` for the no-inference CPU demo."
            )
        model = project.root / "models" / "yolo11n.onnx"
        script = runtime.root / "scripts" / "fetch-models.sh"
        result = run_command(
            [
                script,
                "--only",
                "yolo11n",
                "--dest",
                project.root / "models",
                "--dest-only",
            ],
            cwd=project.root,
            timeout=300,
        )
        if result.returncode != 0 or not model.is_file():
            raise CliError("Could not fetch the pinned YOLO11n model:\n" + result.output[-5000:])
        (project.root / "kitti").mkdir(exist_ok=True)
    _encode_clip(project, runtime)
