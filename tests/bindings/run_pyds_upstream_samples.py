# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run unchanged Apache-2.0 deepstream_python_apps test1–4 with generated clips.

Usage on the Linux CPU image, after building mainstream:
  python3 tests/bindings/run_pyds_upstream_samples.py /path/to/deepstream_python_apps \
      --build build --all

The upstream app files are read directly from that checkout; this harness
only supplies generated media, local dummy inference configs, and a CPU-only
answer to the upstream common/platform_info.py CUDA platform query.
"""

import argparse
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).parents[2]
# The pinned checkout the AMD run uses when DEEPSTREAM_PYTHON_APPS is unset.
SUBMODULE = ROOT / "examples/nvidia/deepstream_python_apps"
BOOTSTRAP = """
import os
import runpy
import sys
import types
cuda = types.ModuleType("cuda")
bindings = types.ModuleType("cuda.bindings")
driver = types.ModuleType("cuda.bindings.driver")
runtime = types.ModuleType("cuda.bindings.runtime")
driver.CUresult = types.SimpleNamespace(CUDA_SUCCESS=0)
driver.cuInit = lambda flags: (1,)
bindings.driver = driver
bindings.runtime = runtime
cuda.bindings = bindings
sys.modules.update({"cuda": cuda, "cuda.bindings": bindings,
                    "cuda.bindings.driver": driver, "cuda.bindings.runtime": runtime})
_hook = os.environ.get("MAINSTREAM_PYDS_BOOTSTRAP_HOOK")
if _hook:
    for _path in _hook.split(os.pathsep):
        # The hooks import pyds_gst_patch from their own directory.
        if os.path.dirname(_path) not in sys.path:
            sys.path.append(os.path.dirname(_path))
        runpy.run_path(_path)
script = sys.argv[1]
sys.argv = sys.argv[1:]
runpy.run_path(script, run_name="__main__")
"""


def execute(argv, *, cwd, env):
    result = subprocess.run(
        argv, cwd=cwd, env=env, text=True, capture_output=True, timeout=45, check=False
    )
    return result.returncode, result.stdout + result.stderr


def amd_run():
    """Main's serial AMD run, or the AMD gate: missing inputs fail there."""
    return (
        os.environ.get("MAINSTREAM_RUN_AMD_PYTHON_APPS") == "1"
        or os.environ.get("MAINSTREAM_REQUIRE_AMD") == "1"
    )


def configure_decoder_env(env, *, amd):
    """Decode on VA on Main's explicit run; keep software-only caps on CPU CI.

    On AMD decodebin picks nvv4l2decoder by rank, as on DeepStream, and its VA
    backend decodes into memory:NVMM, so the samples' NVMM check sees real caps.
    """
    if amd:
        env.pop("MAINSTREAM_CPU_NVMM_ALIAS", None)
        env.pop("GST_PLUGIN_FEATURE_RANK", None)
        env["GST_DEBUG_NO_COLOR"] = "1"
        env["GST_DEBUG"] = ",".join(filter(None, (env.get("GST_DEBUG"), "GST_ELEMENT_FACTORY:4")))
    else:
        env["MAINSTREAM_CPU_NVMM_ALIAS"] = "1"
        env["GST_PLUGIN_FEATURE_RANK"] = ",".join(
            ("vah264dec:0", "vah265dec:0", "vaav1dec:0", "vajpegdec:0")
        )


def assert_va_decode_output(output):
    if 'creating element "vah264dec"' not in output:
        raise AssertionError("VA H.264 decoder was not instantiated")
    if "falling back to dummy" in output or re.search(
        r'creating element "(?:avdec_h264|openh264dec)"', output
    ):
        raise AssertionError("decoder fell back from VA to dummy or software")


def generate_clip(work, env, *, mp4=False, frames=45):
    path = work / ("clip.mp4" if mp4 else "clip.h264")
    argv = [
        "gst-launch-1.0",
        "-q",
        "videotestsrc",
        f"num-buffers={frames}",
        "pattern=ball",
        "!",
        "video/x-raw,format=I420,width=320,height=240,framerate=15/1",
        "!",
        "videoconvert",
        "!",
        "x264enc",
        "tune=zerolatency",
        "speed-preset=ultrafast",
        "bframes=0",
        "key-int-max=15",
        "!",
    ]
    if mp4:
        argv += ["h264parse", "!", "mp4mux", "!"]
    else:
        argv += ["video/x-h264,stream-format=byte-stream,alignment=au", "!"]
    argv += ["filesink", f"location={path}"]
    code, output = execute(argv, cwd=work, env=env)
    if code or not path.is_file() or path.stat().st_size == 0:
        raise RuntimeError(f"generated clip failed ({code}):\n{output}")
    return path


def assert_probe_output(number, output):
    """Check the metadata fields printed by each unmodified upstream probe."""
    if "End-of-stream" not in output:
        raise AssertionError(f"test{number} did not reach EOS")
    if number == 4:
        pattern = (
            r"Frame Number\s*=\s*(\d+)\s+Vehicle Count\s*=\s*(\d+)"
            r"\s+Person Count\s*=\s*(\d+)"
        )
    else:
        pattern = (
            r"Frame Number\s*=\s*(\d+)\s+Number of Objects\s*=\s*(\d+)"
            r"\s+Vehicle_count\s*=\s*(\d+)\s+Person_count\s*=\s*(\d+)"
        )
    matches = re.findall(pattern, output)
    if not matches:
        raise AssertionError(f"test{number} printed no per-frame class counts")
    for values in matches:
        counts = [int(value) for value in values[1:]]
        if number != 4 and sum(counts[1:]) > counts[0]:
            raise AssertionError(f"test{number} class counts exceed object count")
    return len(matches)


def run_sample(number, apps, work, env, bootstrap, clip):
    script = apps / f"deepstream-test{number}" / f"deepstream_test_{number}.py"
    if number == 3:
        args = [
            "-i",
            clip.as_uri(),
            "--no-display",
            "-c",
            str(work / "dstest3_pgie_config.txt"),
            "-g",
            "nvinfer",
        ]
    elif number == 4:
        (work / "broker").mkdir(exist_ok=True)
        args = [
            "-i",
            str(clip),
            "-p",
            "file-adapter",
            "--conn-str",
            f"file:{work / 'broker'}",
            "--no-display",
        ]
    else:
        args = [str(clip)]
    code, output = execute([sys.executable, str(bootstrap), str(script), *args], cwd=work, env=env)
    if env.get("MAINSTREAM_RUN_AMD_PYTHON_APPS") == "1":
        assert_va_decode_output(output)
    try:
        frame_count = assert_probe_output(number, output)
    except AssertionError:
        frame_count = 0
    if code or "Traceback" in output or frame_count < 1:
        tail = "\n".join(output.splitlines()[-25:])
        raise RuntimeError(
            f"upstream test{number} failed (exit={code}, frames={frame_count}):\n{tail}"
        )
    print(f"upstream test{number}: EOS, {frame_count} probe reports")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "upstream", nargs="?", type=pathlib.Path, default=os.environ.get("DEEPSTREAM_PYTHON_APPS")
    )
    parser.add_argument(
        "--sample", type=int, choices=(1, 2, 3, 4), help="run one unmodified upstream app for CTest"
    )
    parser.add_argument("--build", type=pathlib.Path, default=ROOT / "build")
    parser.add_argument("--all", action="store_true", help="also require test3/4 EOS")
    args = parser.parse_args()
    amd = amd_run()
    if args.upstream is None and amd and SUBMODULE.is_dir():
        args.upstream = SUBMODULE
    if args.upstream is None:
        if amd:
            raise RuntimeError("DEEPSTREAM_PYTHON_APPS pinned checkout unavailable")
        print("SKIP deepstream_python_apps checkout unavailable")
        return
    upstream = pathlib.Path(args.upstream).resolve()
    apps = upstream / "apps" if (upstream / "apps").is_dir() else upstream
    build = args.build.resolve()
    if not (build / "gst-plugins").is_dir():
        parser.error(f"GStreamer plugins missing in {build}; build mainstream first")
    selected = [args.sample] if args.sample else ([1, 2, 3, 4] if args.all else [1, 2])
    if not all(
        (apps / f"deepstream-test{n}" / f"deepstream_test_{n}.py").is_file() for n in selected
    ):
        parser.error(f"upstream sample source missing under {apps}")

    with tempfile.TemporaryDirectory(prefix="pyds-upstream-") as name:
        work = pathlib.Path(name)
        bootstrap = work / "bootstrap.py"
        bootstrap.write_text(BOOTSTRAP)
        fixture = ROOT / "tests/apps/sample_test1/dstest1_pgie_config.txt"
        for n in (1, 2, 3, 4):
            shutil.copyfile(fixture, work / f"dstest{n}_pgie_config.txt")
        test2 = ROOT / "tests/apps/test2_e2e/host"
        for name in (
            "dstest2_sgie1_config.txt",
            "dstest2_sgie2_config.txt",
            "dstest2_tracker_config.txt",
        ):
            shutil.copyfile(test2 / name, work / name)
        shutil.copyfile(
            apps / "deepstream-test4/dstest4_msgconv_config.txt",
            work / "dstest4_msgconv_config.txt",
        )
        env = os.environ.copy()
        env["PYTHONDONTWRITEBYTECODE"] = "1"
        env["PYTHONPATH"] = os.pathsep.join((str(ROOT / "src/bindings"), str(apps)))
        plugin_dirs = [str(build / "gst-plugins")]
        plugin_dirs.extend(filter(None, env.get("GST_PLUGIN_PATH", "").split(os.pathsep)))
        env["GST_PLUGIN_PATH"] = os.pathsep.join(plugin_dirs)
        env["GST_REGISTRY"] = str(work / "registry.bin")
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        configure_decoder_env(env, amd=amd)
        probe = subprocess.run(
            [sys.executable, "-c", "import gi, pyds"],
            cwd=work,
            env=env,
            text=True,
            capture_output=True,
            check=False,
        )
        if probe.returncode:
            if "ModuleNotFoundError" in probe.stderr or "ImportError" in probe.stderr:
                if amd:
                    raise RuntimeError(f"required gi/pyds binding unavailable:\n{probe.stderr}")
                print("SKIP optional gi/pyds Python binding unavailable")
                return
            raise RuntimeError(f"pyds import failed:\n{probe.stderr}")
        for factory in ("x264enc", "h264parse", "mp4mux"):
            probe = subprocess.run(
                ["gst-inspect-1.0", factory], cwd=work, env=env, capture_output=True, check=False
            )
            if probe.returncode:
                if amd:
                    raise RuntimeError(f"required GStreamer factory {factory} unavailable")
                print(f"SKIP optional GStreamer factory {factory} unavailable")
                return
        decoder = "vah264dec" if amd else "avdec_h264"
        probe = subprocess.run(
            ["gst-inspect-1.0", decoder], cwd=work, env=env, capture_output=True, check=False
        )
        if probe.returncode:
            if amd:
                raise RuntimeError(f"required GStreamer decoder {decoder} unavailable")
            print(f"SKIP optional GStreamer decoder {decoder} unavailable")
            return
        h264 = generate_clip(work, env) if any(n != 3 for n in selected) else None
        mp4 = generate_clip(work, env, mp4=True) if 3 in selected else None
        for n in selected:
            run_sample(n, apps, work, env, bootstrap, mp4 if n == 3 else h264)


if __name__ == "__main__":
    main()
