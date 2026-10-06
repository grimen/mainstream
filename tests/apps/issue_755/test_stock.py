#!/usr/bin/env python3
"""#755: the stock image-decode app links only memory:NVMM and reaches EOS.

The NVIDIA source rejects a decoder pad whose caps lack memory:NVMM. This
test uses that rule on nvjpegdec, then compiles deepstream-image-decode-test
from the tree and plays one JPEG. A missing RX 7900 XT is a failure. The
test does not skip.
"""

import ctypes
import os
import sys
import tempfile
from pathlib import Path

import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP_C = ROOT / "src/apps/sample_apps/deepstream-image-decode-test/deepstream_image_decode_app.c"
sys.path.insert(0, str(ROOT / "tests/apps/issue_451"))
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


def make_jpeg(dest: Path) -> None:
    harness.run(
        [
            "gst-launch-1.0",
            "-q",
            "videotestsrc",
            "num-buffers=1",
            "pattern=ball",
            "!",
            "video/x-raw,format=I420,width=64,height=64,framerate=1/1",
            "!",
            "jpegenc",
            "!",
            "filesink",
            f"location={dest}",
        ]
    )


def stock_link(jpeg: Path) -> dict:
    """Link the decode pad only when structure 0 carries memory:NVMM."""
    uri = jpeg.resolve().as_uri()
    pipe = Gst.Pipeline.new("stock-image-decode")
    decode = Gst.ElementFactory.make("uridecodebin", "decode")
    convert = Gst.ElementFactory.make("nvvideoconvert", "convert")
    sink = Gst.ElementFactory.make("fakesink", "sink")
    if decode is None or convert is None or sink is None:
        raise RuntimeError("uridecodebin, nvvideoconvert, or fakesink is missing")
    decode.set_property("uri", uri)
    sink.set_property("sync", False)
    sink.set_property("async", False)
    pipe.add(decode)
    pipe.add(convert)
    pipe.add(sink)
    if not convert.link(sink):
        raise RuntimeError("nvvideoconvert did not link to fakesink")
    seen = {"caps": None, "nvmm": False, "linked": False, "buffers": 0}

    def on_buffer(_pad, info):
        if info.type & Gst.PadProbeType.BUFFER:
            seen["buffers"] += 1
        return Gst.PadProbeReturn.OK

    sink.get_static_pad("sink").add_probe(Gst.PadProbeType.BUFFER, on_buffer)

    def on_pad(_element, pad):
        caps = pad.get_current_caps()
        text = caps.to_string() if caps is not None else ""
        seen["caps"] = text
        features = caps.get_features(0) if caps is not None else None
        nvmm = bool(features and features.contains("memory:NVMM"))
        seen["nvmm"] = nvmm
        print(f"pad-added caps={text or 'NONE'}", flush=True)
        if not nvmm:
            print("stock link rejected: structure 0 has no memory:NVMM", flush=True)
            return
        result = pad.link(convert.get_static_pad("sink"))
        seen["linked"] = result == Gst.PadLinkReturn.OK
        print(f"stock link result={result.value_nick}", flush=True)

    decode.connect("pad-added", on_pad)
    pipe.set_state(Gst.State.PLAYING)
    bus = pipe.get_bus()
    msg = bus.timed_pop_filtered(20 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR)
    error = None
    eos = False
    if msg is None:
        error = "no EOS or error within 20s"
    elif msg.type == Gst.MessageType.ERROR:
        err, dbg = msg.parse_error()
        error = f"{err.message} ({dbg})"
    else:
        eos = True
    decoders = []
    iterator = decode.iterate_recurse()
    while True:
        status, element = iterator.next()
        if status != Gst.IteratorResult.OK:
            break
        factory = element.get_factory()
        if factory is None:
            continue
        name = factory.get_name()
        if name in ("nvjpegdec", "vajpegdec", "jpegdec", "avdec_mjpeg"):
            path = ""
            if element.find_property("device-path"):
                path = element.get_property("device-path") or ""
            decoders.append((name, path))
            print(f"decoder={name} device-path={path or '-'}", flush=True)
    pipe.set_state(Gst.State.NULL)
    return {"eos": eos, "error": error, "decoders": decoders, **seen}


def source_is_nvidia(text: str) -> str | None:
    if "nvjpegdec outputs system-memory" in text or "issue-451-jpeg-pad.patch" in text:
        return "#451 edit is still in deepstream_image_decode_app.c"
    if "memory:SystemMemory" in text or "memory:VAMemory" in text:
        return "image-decode app still accepts a non-NVMM decoder pad"
    needle = "gst_caps_features_contains (features, GST_CAPS_FEATURES_NVMM)"
    if needle not in text:
        return "NVIDIA memory:NVMM link check is absent"
    return None


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit("usage: test_stock.py BUILD")
    build = Path(sys.argv[1])
    Gst.init(None)
    failures = []
    pci = render_pci()
    name = hip_name()
    print(f'GPU pci={pci or "missing"} hip="{name}" renderD128', flush=True)
    if pci.lower() != "0x744c":
        failures.append(f"renderD128 pci {pci or 'missing'} is not the RX 7900 XT (0x744c)")
    if "7900" not in name:
        failures.append(f'HIP device 0 name "{name}" is not the RX 7900 XT')

    with tempfile.TemporaryDirectory(prefix="image-decode-stock-") as temp_name:
        work = Path(temp_name)
        jpeg = work / "still.jpg"
        make_jpeg(jpeg)
        outcome = stock_link(jpeg)
    if not outcome["nvmm"]:
        failures.append(
            "stock image-decode link did not see memory:NVMM on the decoder pad: "
            + (outcome["caps"] or "NONE")
        )
    elif not outcome["linked"]:
        failures.append("memory:NVMM pad did not link to nvvideoconvert")
    if not outcome["eos"]:
        failures.append("pipeline did not reach EOS: " + (outcome["error"] or "unknown"))
    if outcome["buffers"] < 1:
        failures.append(f"decoded buffers={outcome['buffers']}")
    names = [item[0] for item in outcome["decoders"]]
    if "nvjpegdec" not in names or "vajpegdec" not in names:
        failures.append(f"decode path was {names or ['none']}, want nvjpegdec and vajpegdec")
    va_paths = [path for dec_name, path in outcome["decoders"] if dec_name == "vajpegdec"]
    if not va_paths or va_paths[0] != "/dev/dri/renderD128":
        failures.append(f"vajpegdec device-path={va_paths or ['missing']}")

    app = APP_C.read_text()
    source_error = source_is_nvidia(app)
    if source_error:
        failures.append(source_error)
        print(f"app source: {source_error}", flush=True)
    else:
        print("app NVIDIA NVMM link present", flush=True)
        print("app #451 edit absent", flush=True)

    if failures:
        for item in failures:
            print(f"FAIL {item}", flush=True)
        raise SystemExit(1)

    model = harness.find_model()
    with tempfile.TemporaryDirectory(prefix="image-decode-app-") as temp_name:
        work = Path(temp_name)
        harness.write_config(work / "dstest_image_decode_pgie_config.txt", model)
        still = work / "still.jpg"
        harness.make_still(still)
        binary = harness.compile_app(build, work)
        plugins = build / "gst-plugins"
        text = harness.play(binary, still, plugins, work)
        frames, objects = harness.assert_case(text, 1, False)
        print(f"app EOS frames={frames} objects={objects} binary={binary.name}", flush=True)
    print("image-decode stock nvmm: passed", flush=True)


if __name__ == "__main__":
    main()
