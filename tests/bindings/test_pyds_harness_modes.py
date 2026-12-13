# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""The explicit AMD suite selects VA and all model-free fixtures."""

import os
import pathlib
import runpy
import subprocess
import tempfile
from unittest import mock

import numpy as np
import pyds_cv2_compat as cv2
from run_pyds_extended_samples import FIXTURES, prepare_configs, rtsp_output_hooks, run_app
from run_pyds_upstream_samples import BOOTSTRAP, assert_va_decode_output, configure_decoder_env


def main():
    env = {"MAINSTREAM_CPU_NVMM_ALIAS": "1"}
    configure_decoder_env(env, amd=True)
    assert "MAINSTREAM_CPU_NVMM_ALIAS" not in env
    # On AMD decodebin picks nvv4l2decoder by rank, as on DeepStream; its VA
    # backend is what assert_va_decode_output looks for. No caps-feature shim:
    # the samples' memory:NVMM check sees the decoder's real caps.
    assert "GST_PLUGIN_FEATURE_RANK" not in env
    assert "MAINSTREAM_PYDS_ACCEPT_VA_CAPS" not in env
    assert "MAINSTREAM_PYDS_VA_HOOK" not in env
    assert "GST_ELEMENT_FACTORY:4" in env["GST_DEBUG"]
    assert_va_decode_output('creating element "vah264dec"')
    for output in (
        "",
        'creating element "vah264dec"\ncreating element "avdec_h264"',
        'creating element "vah264dec"\nbackend vah264dec failed, falling back to dummy',
    ):
        try:
            assert_va_decode_output(output)
        except AssertionError:
            pass
        else:
            raise AssertionError(f"accepted non-VA decoding: {output}")
    configure_decoder_env(env, amd=False)
    assert env["MAINSTREAM_CPU_NVMM_ALIAS"] == "1"
    assert "vah264dec:0" in env["GST_PLUGIN_FEATURE_RANK"]
    configure_decoder_env(env, amd=True)
    assert "GST_PLUGIN_FEATURE_RANK" not in env

    exec(BOOTSTRAP.split("script = sys.argv[1]")[0], {})
    from gi.repository import Gst

    Gst.init(None)
    assert not Gst.CapsFeatures.new_single("memory:VAMemory").contains("memory:NVMM")

    # The RTSP samples send RTP to 224.224.255.255:5400 and serve it with a
    # udpsrc on port 5400 that joins no group, so on a host whose multicast
    # route leaves through a NIC the server never receives a packet. Both the
    # real RTSP server and the stand-in get the same loopback destination.
    here = pathlib.Path(__file__).parent
    assert rtsp_output_hooks(standin=False) == [here / "pyds_rtsp_loopback.py"]
    assert rtsp_output_hooks(standin=True) == [here / "pyds_rtsp_standin.py"]
    runpy.run_path(str(here / "pyds_rtsp_loopback.py"))
    sink = Gst.ElementFactory.make("udpsink", "udpsink")
    sink.set_property("host", "224.224.255.255")
    assert sink.get_property("host") == "127.0.0.1"
    other = Gst.ElementFactory.make("udpsink", "other")
    other.set_property("host", "10.1.2.3")
    assert other.get_property("host") == "10.1.2.3"

    runpy.run_path(str(pathlib.Path(__file__).parent / "pyds_rtsp_standin.py"))
    from gi.repository import GstRtspServer

    server = GstRtspServer.RTSPServer.new()
    factory = GstRtspServer.RTSPMediaFactory.new()
    factory.set_launch("( udpsrc name=pay0 port=5400 )")
    factory.set_shared(True)
    server.get_mount_points().add_factory("/ds-test", factory)
    assert server.attach(None) == 1 and factory.shared
    sink = Gst.ElementFactory.make("udpsink", "udpsink")
    sink.set_property("host", "224.224.255.255")
    assert sink.get_property("host") == "127.0.0.1"
    rtsp_encoder = Gst.ElementFactory.make("x264enc", "encoder")
    tune_reference = Gst.ElementFactory.make("x264enc", "tune-reference")
    tune_reference.set_property("tune", "zerolatency")
    zerolatency = int(tune_reference.get_property("tune"))
    assert zerolatency and int(rtsp_encoder.get_property("tune")) & zerolatency == zerolatency

    runpy.run_path(str(pathlib.Path(__file__).parent / "pyds_mpeg4_compat.py"))
    encoder = Gst.ElementFactory.make("avenc_mpeg4", "encoder")
    codeparser = Gst.ElementFactory.make("mpeg4videoparse", "mpeg4-parser")
    assert encoder.get_factory().get_name() == "x264enc"
    assert codeparser.get_factory().get_name() == "h264parse"
    encoder.set_property("bitrate", 2000000)
    assert encoder.get_property("bitrate") == 2000

    runpy.run_path(str(pathlib.Path(__file__).parent / "pyds_runtime_hook.py"))
    renderer = Gst.ElementFactory.make("nveglglessink", "nvvideo-renderer")
    assert renderer.get_factory().get_name() == "fakesink"
    assert renderer.get_property("sync") is False
    renderer.set_property("gpu_id", 0)

    parser = pathlib.Path(os.environ["PYDS_ANALYTICS_PARSER"])
    with tempfile.TemporaryDirectory() as tmp:
        root = pathlib.Path(tmp)
        bootstrap = root / "bootstrap.py"
        bootstrap.write_text("import runpy,sys\nrunpy.run_path(sys.argv[1], run_name='__main__')\n")
        publisher = root / "publisher.py"
        publisher.write_text(
            "import socket,time\n"
            "sock=socket.socket(socket.AF_INET,socket.SOCK_DGRAM)\n"
            "print('Frame Number=1 Number of Objects=0',flush=True)\n"
            "for _ in range(10):\n"
            " sock.sendto(bytes([0x80,0x60])+bytes(10),('127.0.0.1',5400))\n"
            " time.sleep(0.05)\n"
            "time.sleep(30)\n"
        )
        # The upstream RTSP server's main loop remains live after RTP starts.
        code, output = run_app(
            publisher,
            [],
            root,
            dict(os.environ, PYTHONUNBUFFERED="1"),
            bootstrap,
            timeout=5,
            udp_client=True,
            stop_on_packets=True,
        )
        assert code == 0 and "Frame Number=1" in output
        apps = root / "apps"
        (apps / "deepstream-nvdsanalytics").mkdir(parents=True)
        (apps / "deepstream-nvdsanalytics/config_nvdsanalytics.txt").write_text("[property]\n")
        (apps / "deepstream-ssd-parser").mkdir()
        (apps / "deepstream-ssd-parser/labels.txt").write_text("car\nperson\n")
        for app in (
            "deepstream-imagedata-multistream",
            "deepstream-nvdsanalytics",
            "deepstream-ssd-parser",
            "deepstream-segmentation",
        ):
            work = root / app
            work.mkdir()
            prepare_configs(work, apps, app, parser)
            if app == "deepstream-nvdsanalytics":
                config = (work / "dsnvanalytics_pgie_config.txt").read_text()
                assert f"custom-lib-path={parser}" in config
                assert "NvDsInferParseAnalyticsHostBoxes" in config
            elif app == "deepstream-ssd-parser":
                assert (
                    "output_tensor_meta: true"
                    in (work / "dstest_ssd_nopostprocess.txt").read_text()
                )
            elif app == "deepstream-segmentation":
                assert "network-type=2" in (work / "segmentation_config.txt").read_text()
            else:
                assert (work / "dstest_imagedata_config.txt").is_file()
        image = np.zeros((16, 16, 3), dtype=np.uint8)
        image[..., 2] = 255
        encoded = root / "frame.jpg"
        assert cv2.imwrite(encoded, image)
        assert encoded.read_bytes().startswith(b"\xff\xd8")
        fallback = root / "fallback.jpg"
        with mock.patch.object(cv2.ctypes, "CDLL", side_effect=OSError("libturbojpeg unavailable")):
            assert cv2.imwrite(fallback, image)
        assert fallback.read_bytes().startswith(b"\xff\xd8")
        subprocess.run(
            [
                "gst-launch-1.0",
                "-q",
                "filesrc",
                f"location={fallback}",
                "!",
                "jpegdec",
                "!",
                "fakesink",
            ],
            check=True,
            capture_output=True,
            timeout=10,
        )
        flow_hsv = np.zeros((2, 2, 3), dtype=np.uint8)
        flow_hsv[..., 1:] = 255
        assert cv2.cvtColor(flow_hsv, cv2.COLOR_HSV2BGR)[0, 0].tolist() == [0, 0, 255]
    assert (FIXTURES / "ssd_nvinferserver_config.txt").is_file()
    print("AMD decoder mode and repository-owned configs passed")


if __name__ == "__main__":
    main()
