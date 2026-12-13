# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run the remaining pyds sample apps directly from pinned, unchanged upstream trees.

The DS 9.1 pin is DEEPSTREAM_PYTHON_APPS. The SSD parser was removed before
that pin; DEEPSTREAM_PYTHON_APPS_SSD points to its last upstream revision.
Hardware cases run only with MAINSTREAM_RUN_AMD_PYTHON_APPS=1 so Main can
serialize them on the AMD box. Only an absent v4l2loopback device SKIPs.
"""

import argparse
import importlib.util
import io
import os
import pathlib
import re
import shutil
import socket
import subprocess
import sys
import tarfile
import tempfile
import threading
import time

from run_pyds_upstream_samples import (
    BOOTSTRAP,
    ROOT,
    SUBMODULE,
    amd_run,
    assert_va_decode_output,
    configure_decoder_env,
    generate_clip,
)

SSD_SHA = "6fdeefb7128435873f7794d2242ed48a1471ad7e"
APP_SCRIPTS = {
    "deepstream-test1-usbcam": "deepstream_test_1_usb.py",
    "deepstream-test1-rtsp-out": "deepstream_test1_rtsp_out.py",
    "deepstream-imagedata-multistream": "deepstream_imagedata-multistream.py",
    "deepstream-segmentation": "deepstream_segmentation.py",
    "deepstream-ssd-parser": "deepstream_ssd_parser.py",
    "deepstream-nvdsanalytics": "deepstream_nvdsanalytics.py",
    "deepstream-opticalflow": "deepstream-opticalflow.py",
    "deepstream-demux-multi-in-multi-out": "deepstream_demux_multi_in_multi_out.py",
    "deepstream-preprocess-test": "deepstream_preprocess_test.py",
    "deepstream-custom-binding-test": "deepstream_custom_binding_test.py",
    "runtime_source_add_delete": "deepstream_rt_src_add_del.py",
}

# Exact public probe text from pinned Apache-2.0 app call sites. Each CTest
# must observe these fields as well as EOS, not merely a successful process.
APP_PROBES = {
    "deepstream-test1-usbcam": (r"Frame Number=\d+ Number of Objects=\d+",),
    "deepstream-test1-rtsp-out": (r"Frame Number=\d+ Number of Objects=\d+",),
    "deepstream-imagedata-multistream": (r"Frame Number=\s*\d+.*Number of Objects=\s*\d+",),
    "deepstream-segmentation": (r"Frame Number\s*=\s*\d+\s+Mask shape\s*=",),
    "deepstream-ssd-parser": (r"Frame Number=\d+ Number of Objects=[1-9]\d*",),
    "deepstream-nvdsanalytics": (r"Frame Number=\s*\d+.*Number of Objects=\s*\d+", r"Objs in ROI:"),
    "deepstream-opticalflow": (r"Frame Number=\s*\d+",),
    "deepstream-demux-multi-in-multi-out": (r"Frame Number=\s*\d+.*Number of Objects=\s*\d+",),
    "deepstream-preprocess-test": (
        r"Frame Number=\s*\d+.*Number of Objects=\s*\d+",
        r"frame \d+ src \d+ roi \d+",
    ),
    "deepstream-custom-binding-test": (
        r"custom meta structId::\s*\d+",
        r"custom meta msg::\s*test message \d+",
    ),
    "runtime_source_add_delete": (r"Calling Start \d+", r"Calling Stop \d+"),
}

HARDWARE_APPS = set(APP_SCRIPTS)
CV2_APPS = {"deepstream-imagedata-multistream", "deepstream-segmentation", "deepstream-opticalflow"}
FIXTURES = ROOT / "tests/bindings/fixtures"


def assert_app_output(app, output):
    if "Traceback" in output:
        raise AssertionError(f"{app}: callback traceback")
    if app == "runtime_source_add_delete":
        complete = any(
            marker in output
            for marker in ("All sources stopped quitting", "End-of-stream", "Exiting app")
        )
    else:
        complete = app == "deepstream-test1-rtsp-out" or "End-of-stream" in output
    if not complete:
        raise AssertionError(f"{app}: completion marker missing")
    for pattern in APP_PROBES[app]:
        if not re.search(pattern, output):
            raise AssertionError(f"{app}: probe output missing {pattern}")


def skip(reason):
    print(f"SKIP: {reason}")


def require_factory(name, env):
    result = subprocess.run(
        ["gst-inspect-1.0", name],
        env=env,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    return result.returncode == 0


def run_app(
    script,
    argv,
    work,
    env,
    bootstrap,
    *,
    timeout=90,
    rtsp_client=False,
    udp_client=False,
    stop_on_packets=False,
):
    cmd = [sys.executable, str(bootstrap), str(script), *argv]
    if udp_client:
        packets = []
        stop = threading.Event()
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP) as listener:
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            listener.bind(("127.0.0.1", 5400))
            listener.settimeout(0.2)

            def receive():
                while not stop.is_set():
                    try:
                        packet, _addr = listener.recvfrom(65536)
                    except TimeoutError:
                        continue
                    if len(packet) >= 12 and packet[0] >> 6 == 2:
                        packets.append(len(packet))

            receiver = threading.Thread(target=receive, daemon=True)
            receiver.start()
            with (work / f"{script.stem}.log").open("w+") as capture:
                app = subprocess.Popen(
                    cmd, cwd=work, env=env, stdout=capture, stderr=subprocess.STDOUT
                )
                deadline = time.monotonic() + timeout
                stopped_after_packets = False
                try:
                    while app.poll() is None and time.monotonic() < deadline:
                        if stop_on_packets and packets:
                            capture.flush()
                            output = (work / f"{script.stem}.log").read_text()
                            if all(
                                re.search(pattern, output)
                                for pattern in APP_PROBES["deepstream-test1-rtsp-out"]
                            ):
                                stopped_after_packets = True
                                app.terminate()
                                break
                        time.sleep(0.1)
                    if app.poll() is None and not stopped_after_packets:
                        app.kill()
                        app.wait()
                        capture.flush()
                        output = (work / f"{script.stem}.log").read_text()
                        raise RuntimeError(
                            f"{script.name}: timed out after {timeout}s:\n"
                            f"{output[:1200]}\n...\n{output[-1800:]}"
                        )
                    app.wait(timeout=10)
                finally:
                    if app.poll() is None:
                        app.kill()
                        app.wait()
                    stop.set()
                    receiver.join(timeout=2)
                capture.flush()
                output = (work / f"{script.stem}.log").read_text()
        if not packets:
            raise RuntimeError(
                f"{script.name}: no RTP packets reached local UDP receiver:\n{output[-3000:]}"
            )
        return (0 if stopped_after_packets else app.returncode), output
    client = None
    if rtsp_client:
        client_capture = work / "rtsp-client.h264"
        app_log = work / "rtsp-app.log"
        client_log = work / "rtsp-client.log"
        with app_log.open("w+") as app_capture, client_log.open("w+") as client_capture_log:
            app = subprocess.Popen(
                cmd, cwd=work, env=env, stdout=app_capture, stderr=subprocess.STDOUT
            )
            stopped_after_buffers = False
            try:
                time.sleep(1)
                client = subprocess.Popen(
                    [
                        "gst-launch-1.0",
                        "-q",
                        "rtspsrc",
                        "location=rtsp://127.0.0.1:8554/ds-test",
                        "latency=0",
                        "!",
                        "rtph264depay",
                        "!",
                        "filesink",
                        f"location={client_capture}",
                    ],
                    cwd=work,
                    env=env,
                    stdout=client_capture_log,
                    stderr=subprocess.STDOUT,
                )
                deadline = time.monotonic() + timeout
                while app.poll() is None and time.monotonic() < deadline:
                    if client_capture.exists() and client_capture.stat().st_size > 0:
                        app_capture.flush()
                        output = app_log.read_text()
                        if all(
                            re.search(pattern, output)
                            for pattern in APP_PROBES["deepstream-test1-rtsp-out"]
                        ):
                            stopped_after_buffers = True
                            app.terminate()
                            break
                    if client.poll() is not None:
                        break
                    time.sleep(0.1)
                if app.poll() is None and not stopped_after_buffers:
                    app.kill()
                app.wait(timeout=10)
            finally:
                if app.poll() is None:
                    app.kill()
                    app.wait()
                if client and client.poll() is None:
                    client.terminate()
                    try:
                        client.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        client.kill()
                        client.wait()
            app_capture.flush()
            client_capture_log.flush()
            output = app_log.read_text()
            client_output = client_log.read_text()
        if not client_capture.exists() or client_capture.stat().st_size == 0:
            raise RuntimeError(
                f"local RTSP client received no buffers:\n"
                f"app: {output[-2000:]}\nclient: {client_output[-1000:]}"
            )
        if not stopped_after_buffers and "End-of-stream" not in output:
            raise RuntimeError(f"RTSP sample stopped without completion:\n{output[-3000:]}")
        return (0 if stopped_after_buffers else app.returncode), output
    try:
        result = subprocess.run(
            cmd, cwd=work, env=env, text=True, capture_output=True, timeout=timeout, check=False
        )
    except subprocess.TimeoutExpired as exc:
        output = "".join(
            part.decode(errors="replace") if isinstance(part, bytes) else part
            for part in (exc.stdout, exc.stderr)
            if part
        )
        raise RuntimeError(
            f"{script.name}: timed out after {timeout}s:\n{output[:1200]}\n...\n{output[-1800:]}"
        ) from exc
    return result.returncode, result.stdout + result.stderr


def prepare_configs(work, apps, app, parser):
    fixture = ROOT / "tests/apps/sample_test1/dstest1_pgie_config.txt"
    for name in (
        "dstest1_pgie_config.txt",
        "ds_demux_pgie_config.txt",
        "dstest_imagedata_config.txt",
        "dsnvanalytics_pgie_config.txt",
    ):
        shutil.copyfile(fixture, work / name)
    if app == "deepstream-nvdsanalytics":
        if not parser.is_file():
            raise RuntimeError(f"fixed analytics parser missing: {parser}")
        template = (FIXTURES / "analytics_pgie_config.txt").read_text()
        (work / "dsnvanalytics_pgie_config.txt").write_text(
            template.replace("@PARSER@", str(parser))
        )
        shutil.copyfile(
            ROOT / "tests/apps/test2_e2e/host/dstest2_tracker_config.txt",
            work / "dsnvanalytics_tracker_config.txt",
        )
        shutil.copyfile(apps / app / "config_nvdsanalytics.txt", work / "config_nvdsanalytics.txt")
    if app == "deepstream-preprocess-test":
        shutil.copyfile(apps / app / "config_preprocess.txt", work / "config_preprocess.txt")
    if app == "runtime_source_add_delete":
        host = ROOT / "tests/apps/test2_e2e/host"
        for source, dest in (
            (fixture, "dstest_pgie_config.txt"),
            (host / "dstest2_sgie1_config.txt", "dstest_sgie1_config.txt"),
            (host / "dstest2_sgie2_config.txt", "dstest_sgie2_config.txt"),
            (host / "dstest2_tracker_config.txt", "dstest_tracker_config.txt"),
            (host / "labels_sgie1.txt", "labels_sgie1.txt"),
            (host / "labels_sgie2.txt", "labels_sgie2.txt"),
        ):
            shutil.copyfile(source, work / dest)
    if app == "deepstream-ssd-parser":
        shutil.copyfile(
            FIXTURES / "ssd_nvinferserver_config.txt", work / "dstest_ssd_nopostprocess.txt"
        )
        shutil.copyfile(apps / app / "labels.txt", work / "labels.txt")
    if app == "deepstream-segmentation":
        shutil.copyfile(FIXTURES / "segmentation_pgie_config.txt", work / "segmentation_config.txt")
    return None


def extract_pinned_ssd(base, work):
    """Use the last upstream SSD revision from the existing full Git clone."""
    archive = subprocess.run(
        ["git", "-C", str(base), "archive", SSD_SHA, "apps/deepstream-ssd-parser"],
        capture_output=True,
        check=True,
    ).stdout
    with tarfile.open(fileobj=io.BytesIO(archive)) as files:
        for member in files:
            if not member.isfile():
                continue
            if not member.name.startswith("apps/deepstream-ssd-parser/"):
                raise RuntimeError("unexpected path in pinned SSD archive")
            target = work / member.name
            target.parent.mkdir(parents=True, exist_ok=True)
            with files.extractfile(member) as source:
                target.write_bytes(source.read())


def rtsp_output_hooks(*, standin):
    """Hooks for the samples that publish RTP for an RTSP server.

    The stand-in replaces a missing GstRtspServer and also redirects the RTP
    to loopback; with the real server only the loopback redirect applies.
    """
    name = "pyds_rtsp_standin.py" if standin else "pyds_rtsp_loopback.py"
    return [ROOT / "tests/bindings" / name]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--app", required=True, choices=sorted(APP_SCRIPTS))
    parser.add_argument("--build", type=pathlib.Path, default=ROOT / "build")
    args = parser.parse_args()
    app = args.app
    amd = amd_run()
    ssd_upstream = os.environ.get("DEEPSTREAM_PYTHON_APPS_SSD")
    base_upstream = os.environ.get("DEEPSTREAM_PYTHON_APPS")
    if not base_upstream and amd and SUBMODULE.is_dir():
        base_upstream = str(SUBMODULE)
    legacy_ssd = app == "deepstream-ssd-parser" and not ssd_upstream
    upstream = (ssd_upstream or base_upstream) if app == "deepstream-ssd-parser" else base_upstream
    if not upstream:
        if amd:
            raise RuntimeError(f"pinned upstream source for {app} unavailable")
        skip(f"pinned upstream source for {app} unavailable")
        return
    apps = pathlib.Path(upstream).resolve() / "apps"
    script = apps / app / APP_SCRIPTS[app]
    if not legacy_ssd and not script.is_file():
        if amd:
            raise RuntimeError(f"pinned upstream app source missing: {script}")
        skip(f"pinned upstream app source missing: {script}")
        return
    if app in HARDWARE_APPS and not amd:
        skip(f"{app} waits for Main's serial AMD run")
        return
    if app == "deepstream-test1-usbcam":
        device = os.environ.get("MAINSTREAM_V4L2LOOPBACK_DEVICE")
        if not device or not pathlib.Path(device).exists():
            skip("v4l2loopback device unavailable")
            return
    if app == "deepstream-ssd-parser" and importlib.util.find_spec("numpy") is None:
        raise RuntimeError("SSD parser needs NumPy")
    build = args.build.resolve()
    if not (build / "gst-plugins").is_dir():
        raise RuntimeError(f"build plugins missing: {build}")

    with tempfile.TemporaryDirectory(prefix="pyds-suite-") as name:
        work = pathlib.Path(name)
        common_apps = pathlib.Path(base_upstream).resolve() / "apps" if base_upstream else apps
        if legacy_ssd:
            extract_pinned_ssd(pathlib.Path(upstream).resolve(), work)
            apps = work / "apps"
            script = apps / app / APP_SCRIPTS[app]
        if not script.is_file():
            raise RuntimeError(f"pinned upstream app source missing: {script}")
        bootstrap = work / "bootstrap.py"
        bootstrap.write_text(BOOTSTRAP)
        env = os.environ.copy()
        env["PYTHONDONTWRITEBYTECODE"] = "1"
        env["PYTHONUNBUFFERED"] = "1"
        env["PYTHONPATH"] = os.pathsep.join(
            (str(ROOT / "src/bindings"), str(common_apps), str(apps), str(script.parent))
        )
        if app in CV2_APPS and importlib.util.find_spec("cv2") is None:
            shutil.copyfile(ROOT / "tests/bindings/pyds_cv2_compat.py", work / "cv2.py")
            env["PYTHONPATH"] = os.pathsep.join((str(work), env["PYTHONPATH"]))
        env["GST_PLUGIN_PATH"] = os.pathsep.join(
            [str(build / "gst-plugins"), env.get("GST_PLUGIN_PATH", "")]
        )
        env["GST_REGISTRY"] = str(work / "registry.bin")
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        configure_decoder_env(env, amd=amd)
        fixture = pathlib.Path(
            env.get("PYDS_SUITE_FIXTURE", build / "tests/bindings/libpyds_suite_fixture.so")
        )
        parser_lib = pathlib.Path(
            env.get("PYDS_ANALYTICS_PARSER", build / "tests/bindings/libpyds_analytics_parser.so")
        )
        hooks = []
        if app in (
            "deepstream-opticalflow",
            "deepstream-preprocess-test",
            "deepstream-imagedata-multistream",
        ):
            if not fixture.is_file():
                raise RuntimeError(f"probe metadata fixture missing: {fixture}")
            env["PYDS_SUITE_FIXTURE"] = str(fixture)
            env["MAINSTREAM_PYDS_PROBE_META"] = {
                "deepstream-opticalflow": "opticalflow",
                "deepstream-preprocess-test": "preprocess",
                "deepstream-imagedata-multistream": "imagedata",
            }[app]
            if app == "deepstream-opticalflow":
                env["MAINSTREAM_PYDS_FLOW_DIR"] = str(work / "flow")
            hooks.append(ROOT / "tests/bindings/pyds_probe_meta_hook.py")
        if app in ("deepstream-ssd-parser", "deepstream-segmentation"):
            if not fixture.is_file():
                raise RuntimeError(f"fixed metadata fixture missing: {fixture}")
            env["PYDS_SUITE_FIXTURE"] = str(fixture)
            env["MAINSTREAM_PYDS_FIXED_META"] = (
                "ssd" if app == "deepstream-ssd-parser" else "segmentation"
            )
            hooks.append(ROOT / "tests/bindings/pyds_fixed_meta_hook.py")
        if app == "runtime_source_add_delete":
            hooks.append(ROOT / "tests/bindings/pyds_runtime_hook.py")
        rtsp_standin = False
        if app in ("deepstream-test1-rtsp-out", "deepstream-preprocess-test"):
            rtsp_probe = subprocess.run(
                [sys.executable, "-c", 'import gi; gi.require_version("GstRtspServer", "1.0")'],
                capture_output=True,
                check=False,
            )
            rtsp_standin = rtsp_probe.returncode != 0
            hooks.extend(rtsp_output_hooks(standin=rtsp_standin))
        if app in ("deepstream-ssd-parser", "deepstream-opticalflow") and not require_factory(
            "avenc_mpeg4", env
        ):
            hooks.append(ROOT / "tests/bindings/pyds_mpeg4_compat.py")
        # The sample encodes MPEG-4 (avenc_mpeg4); the compat hook swaps in H.264.
        flow_codec = "h264" if ROOT / "tests/bindings/pyds_mpeg4_compat.py" in hooks else "mpeg4"
        if hooks:
            env["MAINSTREAM_PYDS_BOOTSTRAP_HOOK"] = os.pathsep.join(map(str, hooks))
        prepare_configs(work, apps, app, parser_lib)
        for factory in ("x264enc", "h264parse", "mp4mux", "vah264dec"):
            if not require_factory(factory, env):
                raise RuntimeError(f"{app}: GStreamer factory {factory} unavailable in AMD mode")
        clip = generate_clip(work, env, mp4=False)
        mp4 = generate_clip(
            work, env, mp4=True, frames=240 if app == "runtime_source_add_delete" else 45
        )
        uri = mp4.as_uri()
        if app == "deepstream-test1-usbcam":
            argv = [os.environ["MAINSTREAM_V4L2LOOPBACK_DEVICE"]]
        elif app == "deepstream-test1-rtsp-out":
            argv = ["-i", str(clip), "-e", "1", "-b", "4000"]
        elif app == "deepstream-imagedata-multistream":
            argv = [uri, uri, str(work / "images")]
        elif app == "deepstream-segmentation":
            argv = [
                str(work / "segmentation_config.txt"),
                str(ROOT / "tests/apps/sample_test1/person_clip.jpg"),
                str(work / "masks"),
            ]
        elif app == "deepstream-ssd-parser":
            argv = [str(clip)]
        elif app == "deepstream-nvdsanalytics":
            argv = [uri]
        elif app == "deepstream-opticalflow":
            argv = [uri, str(work / "flow")]
        elif app == "deepstream-demux-multi-in-multi-out":
            argv = ["-i", uri, uri]
        elif app == "deepstream-preprocess-test":
            argv = ["-i", uri]
        elif app == "deepstream-custom-binding-test":
            argv = [str(clip)]
        else:
            argv = [uri]
        feeder = None
        if app == "deepstream-test1-usbcam":
            feeder = subprocess.Popen(
                [
                    "gst-launch-1.0",
                    "-q",
                    "videotestsrc",
                    "is-live=true",
                    "num-buffers=90",
                    "!",
                    "video/x-raw,format=YUY2,width=640,height=480,framerate=30/1",
                    "!",
                    "v4l2sink",
                    f"device={argv[0]}",
                ],
                cwd=work,
                env=env,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.PIPE,
                text=True,
            )
            time.sleep(0.3)
            if feeder.poll() is not None:
                _out, error = feeder.communicate()
                raise RuntimeError(f"v4l2loopback feeder exited: {error[-1200:]}")
        try:
            code, output = run_app(
                script,
                argv,
                work,
                env,
                bootstrap,
                rtsp_client=app == "deepstream-test1-rtsp-out" and not rtsp_standin,
                udp_client=rtsp_standin,
                stop_on_packets=app == "deepstream-test1-rtsp-out" and rtsp_standin,
                timeout=120 if app == "runtime_source_add_delete" else 90,
            )
        finally:
            if feeder:
                if feeder.poll() is None:
                    feeder.kill()
                feeder.communicate(timeout=5)
        if code or "Error:" in output:
            raise RuntimeError(f"{app} failed (exit={code}):\n{output[-3000:]}")
        if app not in ("deepstream-test1-usbcam", "deepstream-segmentation"):
            assert_va_decode_output(output)
        try:
            assert_app_output(app, output)
        except AssertionError as exc:
            raise AssertionError(f"{exc}\n{output[:1500]}\n...\n{output[-3000:]}") from exc
        if app == "deepstream-imagedata-multistream":
            images = list((work / "images").rglob("*.jpg"))
            assert any(
                image.stat().st_size > 2 and image.read_bytes()[:2] == b"\xff\xd8"
                for image in images
            ), "no saved JPEG frame"
        if app == "deepstream-segmentation":
            assert list((work / "masks").glob("*.jpg")), "no saved segmentation mask"
        if app == "deepstream-opticalflow":
            images = list((work / "flow").rglob("*.jpg"))
            assert any(
                image.stat().st_size > 2 and image.read_bytes()[:2] == b"\xff\xd8"
                for image in images
            ), "no saved flow JPEG"
            assert (work / "out.mp4").stat().st_size > 0, "no encoded optical-flow video"
            assert "MAINSTREAM_FLOW_EOS_AFTER_IMAGE" in output, "flow metadata/image EOS missing"
            video = subprocess.run(
                [
                    "ffprobe",
                    "-v",
                    "error",
                    "-select_streams",
                    "v:0",
                    "-show_entries",
                    "stream=codec_name",
                    "-of",
                    "csv=p=0",
                    str(work / "out.mp4"),
                ],
                check=True,
                capture_output=True,
                text=True,
                timeout=15,
            )
            assert video.stdout.strip() == flow_codec, (
                f"optical-flow MP4 stream is {video.stdout.strip()!r}, expected {flow_codec}"
            )
        if app == "deepstream-ssd-parser":
            assert (work / "out.mp4").stat().st_size > 0, "no encoded SSD output video"
        print(f"{app}: completion and key probe output asserted")


if __name__ == "__main__":
    main()
