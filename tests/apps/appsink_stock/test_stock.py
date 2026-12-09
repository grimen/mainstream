#!/usr/bin/env python3
"""The stock appsrc callback sees EOS without an added appsink signal.

NVIDIA's new_sample pulls one sample and prints when gst_app_sink_is_eos is
already true. It does not subscribe to the appsink "eos" signal. This test
uses that callback on a real appsink, then compiles
deepstream-appsrc-cuda-test from the tree and plays it. A missing RX 7900 XT
is a failure. The test does not skip.
"""

import ctypes
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import gi

gi.require_version("Gst", "1.0")
gi.require_version("GstApp", "1.0")
from gi.repository import GLib, Gst, GstApp

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP_C = ROOT / "src/apps/sample_apps/deepstream-appsrc-cuda-test/deepstream_appsrc_cuda_test_app.c"
EOS_LINE = "EOS received in Appsink********"
sys.path.insert(0, str(ROOT / "tests/apps/appsrc_cuda"))
import harness  # noqa: E402


def hip_name() -> str:
    lib = ctypes.CDLL("libamdhip64.so")
    lib.hipInit.argtypes = [ctypes.c_uint]
    lib.hipInit.restype = ctypes.c_int
    lib.hipGetDeviceProperties.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.hipGetDeviceProperties.restype = ctypes.c_int
    if lib.hipInit(0) != 0:
        return ""
    buf = ctypes.create_string_buffer(65536)
    if lib.hipGetDeviceProperties(ctypes.cast(buf, ctypes.c_void_p), 0) != 0:
        return ""
    return buf.value.decode(errors="replace")


def render_pci() -> str:
    path = Path("/sys/class/drm/renderD128/device/device")
    if not path.is_file():
        return ""
    return path.read_text().strip()


def stock_probe() -> dict:
    """Pull samples the way new_sample does. Do not connect the eos signal."""
    pipe = Gst.parse_launch(
        "videotestsrc num-buffers=2 pattern=ball ! "
        "video/x-raw,format=RGB,width=64,height=64,framerate=30/1 ! "
        "appsink name=app-sink emit-signals=true sync=false"
    )
    sink = pipe.get_by_name("app-sink")
    factory = sink.get_factory()
    plugin = factory.get_plugin().get_name() if factory is not None else "missing"
    rank = factory.get_rank() if factory is not None else -1
    print(f"appsink plugin={plugin} rank={rank}")
    seen = {"eos": 0, "samples": 0}

    def on_sample(element):
        sample = GstApp.AppSink.pull_sample(element)
        if GstApp.AppSink.is_eos(element):
            print(EOS_LINE)
            seen["eos"] += 1
        if sample is not None:
            seen["samples"] += 1
            return Gst.FlowReturn.OK
        return Gst.FlowReturn.ERROR

    sink.connect("new-sample", on_sample)
    loop = GLib.MainLoop()
    bus = pipe.get_bus()
    bus.add_signal_watch()
    state = {"bus": "timeout"}

    def on_message(_bus, message):
        if message.type == Gst.MessageType.EOS:
            state["bus"] = "eos"
            loop.quit()
        elif message.type == Gst.MessageType.ERROR:
            error, _debug = message.parse_error()
            state["bus"] = f"error:{error.message}"
            print(f"bus ERROR {error.message}")
            loop.quit()

    bus.connect("message", on_message)
    pipe.set_state(Gst.State.PLAYING)
    GLib.timeout_add_seconds(20, loop.quit)
    loop.run()
    pipe.set_state(Gst.State.NULL)
    print(
        f"stock callback samples={seen['samples']} eos_prints={seen['eos']} bus={state['bus']}"
    )
    return {"eos": seen["eos"], "samples": seen["samples"], "bus": state["bus"], "plugin": plugin}


def source_problems(text: str) -> list[str]:
    problems = []
    if "gst_app_sink_is_eos" not in text or "new-sample" not in text:
        problems.append("stock new-sample EOS check is missing")
    if "appsink_eos" in text or 'g_signal_connect (appsink, "eos"' in text:
        problems.append("added appsink eos signal is still in the app")
    if "appsink EOS is not delivered as a new-sample" in text:
        problems.append("appsink EOS paper-over comment is still in the app")
    return problems


def play_app(build: Path) -> str:
    model = harness.find_model()
    image = harness.find_image()
    plugins = build / "gst-plugins"
    with tempfile.TemporaryDirectory(prefix="appsink-stock-") as temp:
        work = Path(temp)
        app = harness.compile_app(build, work)
        harness.write_config(work / "dstest_appsrc_config.txt", model)
        raw = work / "input.rgba"
        harness.make_raw(image, "RGBA", raw)
        env = os.environ.copy()
        env["GST_PLUGIN_PATH"] = os.environ.get(
            "GST_PLUGIN_PATH", f"{build / 'gst-plugins-appsink'}:{plugins}"
        )
        env["USE_NEW_NVSTREAMMUX"] = "yes"
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["GST_DEBUG_NO_COLOR"] = "1"
        env["LD_LIBRARY_PATH"] = "/opt/rocm/lib:" + env.get("LD_LIBRARY_PATH", "")
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        env.pop("MAINSTREAM_INFER_PROVIDER", None)
        copied = (work / "deepstream_appsrc_cuda_test_app.c").read_text()
        if source_problems(copied):
            raise RuntimeError("compiled source is not the stock app")
        print(f"compiled {app.name} from deepstream_appsrc_cuda_test_app.c")
        result = subprocess.run(
            [str(app), str(raw), str(harness.WIDTH), str(harness.HEIGHT), str(harness.FPS), "RGBA"],
            cwd=work,
            env=env,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=300,
            check=False,
        )
    print(result.stdout)
    if result.returncode != 0:
        raise RuntimeError(f"app exited {result.returncode}")
    return result.stdout


def main() -> None:
    if len(sys.argv) != 2:
        raise RuntimeError("usage: test_stock.py BUILD_DIR")
    build = Path(sys.argv[1]).resolve()
    Gst.init(None)
    pci = render_pci()
    name = hip_name()
    print(f'GPU pci={pci} hip="{name}" renderD128')
    probe = stock_probe()
    problems = source_problems(APP_C.read_text())
    for problem in problems:
        print(f"app source: {problem}")
    if not problems:
        print("app source: stock new-sample check present, eos signal absent")
    failed = []
    if pci != "0x744c" or "7900" not in name:
        failed.append(f"expected RX 7900 XT on renderD128, got pci={pci} hip={name!r}")
    if probe["samples"] < 1 or probe["bus"] != "eos" or probe["eos"] != 1:
        failed.append(
            f"stock callback did not see one EOS "
            f"(samples={probe['samples']} eos_prints={probe['eos']} bus={probe['bus']})"
        )
    failed.extend(problems)
    if failed:
        for item in failed:
            print(f"FAIL {item}")
        sys.exit(1)
    text = play_app(build)
    prints = text.count(EOS_LINE)
    device = re.search(r"APPSRC_CUDA_DEVICE: name=(.*) integrated=(\d+)", text)
    if prints != 1 or "End of stream" not in text or "APPSRC_CUDA_APPSINK_EOS" not in text:
        print(f"FAIL app EOS prints={prints}")
        sys.exit(1)
    if not device or device.group(2) != "0" or "7900" not in device.group(1):
        print(f"FAIL app device line {device.group(0) if device else 'missing'}")
        sys.exit(1)
    print(f"app EOS prints={prints} device={device.group(1)}")
    print("appsink stock eos: passed")


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print(f"FAIL {error}", file=sys.stderr)
        sys.exit(1)
