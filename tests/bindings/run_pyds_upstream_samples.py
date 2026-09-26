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
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).parents[2]
BOOTSTRAP = '''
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
script = sys.argv[1]
sys.argv = sys.argv[1:]
runpy.run_path(script, run_name="__main__")
'''


def execute(argv, *, cwd, env):
    result = subprocess.run(argv, cwd=cwd, env=env, text=True, capture_output=True,
                            timeout=45, check=False)
    return result.returncode, result.stdout + result.stderr


def generate_clip(work, env, *, mp4=False):
    path = work / ("clip.mp4" if mp4 else "clip.h264")
    argv = ["gst-launch-1.0", "-q", "videotestsrc", "num-buffers=45", "pattern=ball",
            "!", "video/x-raw,width=320,height=240,framerate=15/1", "!", "videoconvert",
            "!", "x264enc", "tune=zerolatency", "speed-preset=ultrafast", "bframes=0",
            "key-int-max=15", "!"]
    if mp4:
        argv += ["h264parse", "!", "mp4mux", "!"]
    else:
        argv += ["video/x-h264,stream-format=byte-stream,alignment=au", "!"]
    argv += ["filesink", f"location={path}"]
    code, output = execute(argv, cwd=work, env=env)
    if code or not path.is_file() or path.stat().st_size == 0:
        raise RuntimeError(f"generated clip failed ({code}):\n{output}")
    return path


def run_sample(number, apps, work, env, bootstrap, clip):
    script = apps / f"deepstream-test{number}" / f"deepstream_test_{number}.py"
    if number == 3:
        args = ["-i", clip.as_uri(), "--no-display", "-c",
                str(work / "dstest3_pgie_config.txt"), "-g", "nvinfer"]
    elif number == 4:
        (work / "broker").mkdir(exist_ok=True)
        args = ["-i", str(clip), "-p", "file-adapter", "--conn-str",
                f"file:{work / 'broker'}", "--no-display"]
    else:
        args = [str(clip)]
    code, output = execute([sys.executable, str(bootstrap), str(script), *args],
                           cwd=work, env=env)
    frame_count = output.count("Frame Number")
    if code or "End-of-stream" not in output or "Traceback" in output or frame_count < 1:
        tail = "\n".join(output.splitlines()[-25:])
        raise RuntimeError(f"upstream test{number} failed (exit={code}, frames={frame_count}):\n{tail}")
    print(f"upstream test{number}: EOS, {frame_count} probe reports")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("upstream", nargs="?", type=pathlib.Path,
                        default=os.environ.get("DEEPSTREAM_PYTHON_APPS"))
    parser.add_argument("--sample", type=int, choices=(1, 2, 3, 4),
                        help="run one unmodified upstream app for CTest")
    parser.add_argument("--build", type=pathlib.Path, default=ROOT / "build")
    parser.add_argument("--all", action="store_true", help="also require test3/4 EOS")
    args = parser.parse_args()
    if args.upstream is None:
        print("SKIP deepstream_python_apps checkout unavailable")
        return
    upstream = pathlib.Path(args.upstream).resolve()
    apps = upstream / "apps" if (upstream / "apps").is_dir() else upstream
    build = args.build.resolve()
    if not (build / "gst-plugins").is_dir():
        parser.error(f"GStreamer plugins missing in {build}; build mainstream first")
    selected = [args.sample] if args.sample else ([1, 2, 3, 4] if args.all else [1, 2])
    if not all((apps / f"deepstream-test{n}" / f"deepstream_test_{n}.py").is_file()
               for n in selected):
        parser.error(f"upstream sample source missing under {apps}")

    with tempfile.TemporaryDirectory(prefix="pyds-upstream-") as name:
        work = pathlib.Path(name)
        bootstrap = work / "bootstrap.py"
        bootstrap.write_text(BOOTSTRAP)
        fixture = ROOT / "tests/apps/sample_test1/dstest1_pgie_config.txt"
        for n in (1, 2, 3, 4):
            shutil.copyfile(fixture, work / f"dstest{n}_pgie_config.txt")
        test2 = ROOT / "tests/apps/test2_e2e/host"
        for name in ("dstest2_sgie1_config.txt", "dstest2_sgie2_config.txt",
                     "dstest2_tracker_config.txt"):
            shutil.copyfile(test2 / name, work / name)
        shutil.copyfile(apps / "deepstream-test4/dstest4_msgconv_config.txt",
                        work / "dstest4_msgconv_config.txt")
        env = os.environ.copy()
        env["PYTHONPATH"] = os.pathsep.join((str(ROOT / "src/bindings"), str(apps)))
        plugin_dirs = [str(build / "gst-plugins")]
        plugin_dirs.extend(filter(None, env.get("GST_PLUGIN_PATH", "").split(os.pathsep)))
        env["GST_PLUGIN_PATH"] = os.pathsep.join(plugin_dirs)
        env["GST_REGISTRY"] = str(work / "registry.bin")
        # CPU test3 uses the supported NVMM alias path for decodebin caps probes.
        env["MAINSTREAM_CPU_NVMM_ALIAS"] = "1"
        probe = subprocess.run([sys.executable, "-c", "import gi, pyds"], cwd=work,
                               env=env, text=True, capture_output=True, check=False)
        if probe.returncode:
            if "ModuleNotFoundError" in probe.stderr or "ImportError" in probe.stderr:
                print("SKIP optional gi/pyds Python binding unavailable")
                return
            raise RuntimeError(f"pyds import failed:\n{probe.stderr}")
        for factory in ("x264enc", "h264parse", "mp4mux", "avdec_h264"):
            probe = subprocess.run(["gst-inspect-1.0", factory], cwd=work, env=env,
                                   capture_output=True, check=False)
            if probe.returncode:
                print(f"SKIP optional GStreamer factory {factory} unavailable")
                return
        h264 = generate_clip(work, env) if any(n != 3 for n in selected) else None
        mp4 = generate_clip(work, env, mp4=True) if 3 in selected else None
        for n in selected:
            run_sample(n, apps, work, env, bootstrap, mp4 if n == 3 else h264)


if __name__ == "__main__":
    main()
