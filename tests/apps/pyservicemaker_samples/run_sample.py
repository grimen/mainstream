#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run unchanged Service Maker Python samples on generated host video."""

from __future__ import annotations

import contextlib
import importlib.util
import importlib.util as importlib_util
import io
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from datetime import UTC, datetime, timedelta
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SAMPLES = ROOT / "src/service-maker/sources/apps/python"
sys.path.insert(0, str(ROOT / "src/bindings"))


def make_clip(tmp: Path, frames: int = 8) -> Path:
    if not shutil.which("gst-launch-1.0"):
        print("SKIP gst-launch-1.0 unavailable")
        raise SystemExit(0)
    clip = tmp / "generated.mp4"
    command = [
        "gst-launch-1.0",
        "-q",
        "-e",
        "videotestsrc",
        f"num-buffers={frames}",
        "!",
        "video/x-raw,format=I420,width=160,height=120,framerate=30/1",
        "!",
        "x264enc",
        "tune=zerolatency",
        "!",
        "h264parse",
        "!",
        "mp4mux",
        "!",
        "filesink",
        f"location={clip}",
    ]
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    if result.returncode:
        if 'no element "x264enc"' in result.stderr:
            print("SKIP x264enc unavailable for generated sample video")
            raise SystemExit(0)
        raise RuntimeError(result.stderr)
    assert clip.stat().st_size > 0, "generated clip is empty"
    return clip


def make_h264(tmp: Path, frames: int = 8) -> Path:
    clip = tmp / "generated.h264"
    command = [
        "gst-launch-1.0",
        "-q",
        "-e",
        "videotestsrc",
        f"num-buffers={frames}",
        "!",
        "video/x-raw,format=I420,width=160,height=120,framerate=30/1",
        "!",
        "x264enc",
        "tune=zerolatency",
        "byte-stream=true",
        "bframes=0",
        "key-int-max=15",
        "!",
        "video/x-h264,stream-format=byte-stream",
        "!",
        "filesink",
        f"location={clip}",
    ]
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    if result.returncode:
        raise RuntimeError(result.stderr)
    assert clip.stat().st_size > 0, "generated H264 clip is empty"
    return clip


def module(api: str, app: str):
    path = SAMPLES / api / f"{app}_app" / f"{app}.py"
    spec = importlib.util.spec_from_file_location(f"sample_{api}_{app}", path)
    loaded = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(loaded)
    return loaded


def run_flow(number: int, clip: Path, config: Path, out_dir: Path):
    app = f"deepstream_test{number}"
    sample = module("flow_api", app)
    for name in (
        "CONFIG_FILE_PATH",
        "PGIE_CONFIG_FILE_PATH",
        "SGIE1_CONFIG_FILE_PATH",
        "SGIE2_CONFIG_FILE_PATH",
    ):
        if hasattr(sample, name):
            setattr(sample, name, str(config))
    if number == 5:
        import yaml

        for name in (
            "PGIE_CONFIG_FILE_PATH",
            "SGIE1_CONFIG_FILE_PATH",
            "SGIE2_CONFIG_FILE_PATH",
        ):
            setattr(sample, name, str(config))
        sample.MSGCONV_CONFIG_FILE = None
        sample.MSGBROKER_CONN_STR = "file:" + str(out_dir)
        source_list = out_dir.parent / "flow5_source.yaml"
        source_list.write_text(
            yaml.safe_dump(
                {
                    "source-list": [
                        {"uri": clip.as_uri(), "sensor-id": "sensor1", "sensor-name": "generated"}
                    ],
                    "source-config": {
                        "source-bin": "nvurisrcbin",
                        "properties": {"file-loop": False},
                    },
                }
            )
        )
        sample.deepstream_test5_app(str(source_list))
    elif number == 4:
        sample.CONFIG_MSGCONV_PATH = None
        sample.MSGBROKER_CONN_STR = "file:" + str(out_dir)
        sample.deepstream_test4_app(str(clip))
    elif number == 3:
        sample.deepstream_test3_app([str(clip), str(clip)])
    else:
        getattr(sample, f"deepstream_test{number}_app")(str(clip))
    return sample


def run_pipeline(number: int, clip: Path, h264: Path, config: Path, out_dir: Path, tmp: Path):
    import yaml

    app = f"deepstream_test{number}"
    sample = module("pipeline_api", app)
    source_name = "test5_b2_x86.yaml" if number == 5 else f"dstest{number}_config_x86.yaml"
    source = SAMPLES / "pipeline_api" / f"{app}_app" / source_name
    data = yaml.safe_load(source.read_text())
    for node in data["deepstream"]["nodes"]:
        props = node.get("properties") or {}
        if "location" in props:
            props["location"] = str(h264)
        if "uri" in props:
            props["uri"] = clip.as_uri()
        if "config-file-path" in props:
            props["config-file-path"] = str(config)
        if node["type"] == "nvmsgconv":
            props.pop("config", None)
            props["msg2p-newapi"] = True
            props["frame-interval"] = 1
        if node["type"] == "nvmsgbroker":
            props["conn-str"] = "file:" + str(out_dir)
            props["dummy"] = False
        node["properties"] = props
    fixture = tmp / f"test{number}_x86.yaml"
    fixture.write_text(yaml.safe_dump(data))
    if number == 5:
        from argparse import Namespace

        source_path = source.parent / "source_list_static.yaml"
        sources = yaml.safe_load(source_path.read_text())
        for item in sources["source-list"]:
            item["uri"] = clip.as_uri()
        sources["source-config"]["properties"]["file-loop"] = False
        source_fixture = tmp / "test5_sources.yaml"
        source_fixture.write_text(yaml.safe_dump(sources))
        sample.main(
            Namespace(
                pipeline_config=[str(fixture)],
                source_config=[str(source_fixture)],
                label_file=None,
                perf_measurement_interval_sec=1,
                hide_stream_name=True,
            )
        )
    else:
        sample.main(str(fixture))


def run_appsrc(api: str, clip: Path):
    sample = module(api, "deepstream_appsrc_test")
    if api == "flow_api":
        sample.deepstream_appsrc_test_app([clip.as_uri()])
    else:
        sample.main(["deepstream_appsrc_test.py", clip.as_uri()])


def run_smart_record(api: str, clip: Path, config: Path, tmp: Path):
    sample = module(api, "deepstream_sr_test")
    sample.CONFIG_FILE_PATH = str(config)
    sample.MUXER_WIDTH = 1280
    sample.MUXER_HEIGHT = 720
    previous_dir = Path.cwd()
    try:
        os.chdir(tmp)
        if api == "flow_api":
            import yaml

            source = tmp / "sr_sources.yaml"
            source.write_text(
                yaml.safe_dump(
                    {
                        "source-list": [
                            {
                                "uri": clip.as_uri(),
                                "sensor-id": "UniqueSensorId1",
                                "sensor-name": "generated",
                            }
                        ],
                        "source-config": {
                            "source-bin": "nvurisrcbin",
                            "properties": {"file-loop": False},
                        },
                    }
                )
            )
            sample.main(str(source), "local")
        else:
            sample.main([clip.as_uri()], "local")
    finally:
        os.chdir(previous_dir)
    import gi

    gi.require_version("Gst", "1.0")
    gi.require_version("GstPbutils", "1.0")
    from gi.repository import Gst, GstPbutils

    files = list(tmp.glob("Smart_Record*.mp4"))
    assert files, f"{api} smart-record sample produced no MP4 file"
    discoverer = GstPbutils.Discoverer.new(5 * Gst.SECOND)
    for video in files:
        assert video.stat().st_size > 1024, f"{video} is empty"
        check = subprocess.run(
            [
                "gst-launch-1.0",
                "-q",
                "filesrc",
                f"location={video}",
                "!",
                "qtdemux",
                "!",
                "h264parse",
                "!",
                "fakesink",
            ],
            capture_output=True,
            text=True,
            timeout=20,
            check=False,
        )
        assert check.returncode == 0, f"recorded MP4 could not be decoded: {check.stderr}"
        media = discoverer.discover_uri(video.as_uri())
        assert media.get_result() == GstPbutils.DiscovererResult.OK
        assert media.get_duration() > 0, f"{video} has no video duration"
    print(f"{api} smart record: {len(files)} playable MP4 file(s), EOS reached")


def run_cloud_signal(clip: Path, config: Path, tmp: Path):
    """Exercise the unmodified Pipeline Kafka SR graph with a cloud-mode signal.

    This deterministic signal checks the mode-1 native recording branch even
    when no local Kafka broker is available to CI.
    """
    import gi

    gi.require_version("Gst", "1.0")
    gi.require_version("GstPbutils", "1.0")
    from gi.repository import Gst, GstPbutils
    from pyservicemaker import signal

    sample = module("pipeline_api", "deepstream_sr_test")
    sample.CONFIG_FILE_PATH = str(config)
    sample.MUXER_WIDTH = 1280
    sample.MUXER_HEIGHT = 720

    class CloudTrigger(signal.Emitter):
        def attach(self, name, source):
            if name != "start-sr":
                return
            source = source.gst
            frames = 0

            def on_pad(_source, pad):
                if not pad.get_name().startswith("vsrc_"):
                    return

                def on_buffer(_pad, _info):
                    nonlocal frames
                    frames += 1
                    if frames == 30:
                        source.emit("start-sr", None, 1, 2, None)
                    return Gst.PadProbeReturn.OK

                pad.add_probe(Gst.PadProbeType.BUFFER, on_buffer)

            source.connect("pad-added", on_pad)

    old_create = sample.CommonFactory.create
    sample.CommonFactory.create = staticmethod(lambda *_: CloudTrigger())
    previous_dir = Path.cwd()
    try:
        os.chdir(tmp)
        sample.main([clip.as_uri()], "kafka")
    finally:
        os.chdir(previous_dir)
        sample.CommonFactory.create = staticmethod(old_create)
    files = list(tmp.glob("Smart_Record*.mp4"))
    assert files, "cloud-mode start-sr did not create a recording"
    discoverer = GstPbutils.Discoverer.new(5 * Gst.SECOND)
    assert any(
        file.stat().st_size > 1024 and discoverer.discover_uri(file.as_uri()).get_duration() > 0
        for file in files
    ), "cloud-mode recording has no positive duration"
    print(f"pipeline cloud SR signal: {len(files)} playable MP4 file(s)")


def run_live_kafka_sr(api: str, clip: Path, config: Path, tmp: Path):
    """Run the unchanged cloud SR sample and send its documented Kafka trigger."""
    import gi
    from kafka import KafkaProducer

    gi.require_version("Gst", "1.0")
    gi.require_version("GstPbutils", "1.0")
    from gi.repository import Gst, GstPbutils

    sample = module(api, "deepstream_sr_test")
    sample.CONFIG_FILE_PATH = str(config)
    sample.MUXER_WIDTH = 1280
    sample.MUXER_HEIGHT = 720
    errors = []

    def run_sample():
        try:
            sample.main([clip.as_uri()], "cloud" if api == "flow_api" else "kafka")
        except Exception as exc:
            errors.append(exc)

    previous_dir = Path.cwd()
    os.chdir(tmp)
    thread = threading.Thread(target=run_sample, name="live-kafka-sr-sample", daemon=True)
    try:
        thread.start()
        # Give the consumer its subscription before publishing a command.
        time.sleep(2)
        producer = KafkaProducer(
            bootstrap_servers=["localhost:9092"],
            value_serializer=lambda value: json.dumps(value).encode(),
        )
        try:
            now = datetime.now(UTC)
            command = {
                "command": "start-recording",
                "start": (now - timedelta(seconds=1)).isoformat(),
                "end": (now + timedelta(seconds=2)).isoformat(),
                "sensor": {"id": "HWY_20_AND_LOCUST__EBA__4_11_2018_4_59_59_508_AM_UTC-07_00"},
            }
            producer.send("sr-test", command).get(timeout=10)
            producer.flush(timeout=10)
        finally:
            producer.close()
        thread.join(timeout=30)
        assert not thread.is_alive(), "cloud SR sample failed to reach EOS"
        assert not errors, f"cloud SR sample failed: {errors}"
        files = list(tmp.glob("Smart_Record*.mp4"))
        assert files, "Kafka start-recording command produced no MP4"
        discoverer = GstPbutils.Discoverer.new(5 * Gst.SECOND)
        assert any(
            file.stat().st_size > 1024 and discoverer.discover_uri(file.as_uri()).get_duration() > 0
            for file in files
        ), "Kafka recording has no positive duration"
        print(f"{api} Kafka smart record: {len(files)} playable MP4 file(s)")
    finally:
        os.chdir(previous_dir)


def run_kafka(h264: Path, config: Path):
    if importlib_util.find_spec("kafka") is None:
        print("SKIP kafka-python unavailable", file=sys.stderr)
        return False
    try:
        with socket.create_connection(("localhost", 9092), timeout=1):
            pass
    except OSError:
        print("SKIP local Kafka unavailable on localhost:9092", file=sys.stderr)
        return False
    sample = module("pipeline_api", "deepstream_kafka_test")
    sample.PGIE_CONFIG_FILE_PATH = str(config)
    sent = []
    producer = sample.producer

    class CountingProducer:
        def send(self, topic, value):
            future = producer.send(topic=topic, value=value)
            sent.append(future)
            return future

    sample.producer = CountingProducer()
    sample.main(str(h264))
    for future in sent:
        future.get(timeout=10)
    producer.flush(timeout=10)
    producer.close()
    assert len(sent) >= 8, f"Kafka sample sent {len(sent)} records, expected >= 8"
    return True


def main() -> int:
    variants = {
        "flow1",
        "flow2",
        "flow3",
        "flow4",
        "flow5",
        "pipeline1",
        "pipeline2",
        "pipeline3",
        "pipeline4",
        "pipeline5",
        "flow_appsrc",
        "pipeline_appsrc",
        "pipeline_kafka",
        "flow_sr",
        "pipeline_sr",
        "pipeline_sr_cloud_signal",
        "flow_sr_kafka",
        "pipeline_sr_kafka",
    }
    if len(sys.argv) != 2 or sys.argv[1] not in variants:
        raise SystemExit("usage: run_sample.py " + "|".join(sorted(variants)))
    if (
        sys.argv[1] in {"pipeline1", "flow_appsrc", "pipeline_appsrc"}
        and importlib_util.find_spec("torch") is None
    ):
        # The upstream sample imports torch. On the GPU host torch comes from the
        # optional profile, so the skip names it.
        print(
            "SKIP torch unavailable for this upstream sample: the --with-torch profile "
            "(sh scripts/gpu-host-test-env.sh --with-torch) is not installed"
        )
        return 0
    if not Path("/dev/dri/renderD128").exists():
        # No AMD device: nvvideoconvert's NVMM output needs the opt-in
        # host-backed alias, as the other CPU sample runs set it.
        os.environ.setdefault("MAINSTREAM_CPU_NVMM_ALIAS", "1")
    try:
        import gi

        gi.require_version("Gst", "1.0")
        from gi.repository import Gst
    except (ImportError, ValueError, OSError):
        print("SKIP GStreamer Python bindings unavailable")
        return 0
    Gst.init(None)
    if sys.argv[1] in {"flow_sr_kafka", "pipeline_sr_kafka"}:
        if importlib_util.find_spec("kafka") is None:
            print("SKIP kafka-python unavailable for smart-record trigger")
            return 0
        try:
            with socket.create_connection(("localhost", 9092), timeout=1):
                pass
        except OSError:
            print("SKIP local Kafka unavailable on localhost:9092")
            return 0
    required = ("nvurisrcbin", "nvstreammux", "nvinfer", "nvdsosd", "nveglglessink")
    if sys.argv[1] in {"flow4", "flow5", "pipeline4", "pipeline5"}:
        required += ("nvmsgconv", "nvmsgbroker")
    missing = [name for name in required if Gst.ElementFactory.find(name) is None]
    if missing:
        print("SKIP missing GStreamer factories: " + ", ".join(missing))
        return 0
    with tempfile.TemporaryDirectory(prefix="psm-samples-") as directory:
        tmp = Path(directory)
        clip = make_clip(
            tmp,
            frames=240
            if sys.argv[1] in {"flow_sr_kafka", "pipeline_sr_kafka"}
            else 150
            if sys.argv[1] == "pipeline_sr_cloud_signal"
            else 120
            if sys.argv[1] in {"flow_sr", "pipeline_sr"}
            else 8,
        )
        h264 = (
            make_h264(tmp)
            if sys.argv[1].startswith("pipeline")
            and (sys.argv[1][-1].isdigit() or sys.argv[1] == "pipeline_kafka")
            else None
        )
        config = tmp / "dummy-infer.txt"
        config.write_text(
            "[property]\ngpu-id=0\nbatch-size=1\nnetwork-mode=0\n"
            "network-type=0\ninfer-dims=3;640;640\ngie-unique-id=1\ninterval=0\n"
        )
        out_dir = tmp / "broker"
        out_dir.mkdir()
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            if sys.argv[1] == "flow_appsrc":
                run_appsrc("flow_api", clip)
            elif sys.argv[1] == "pipeline_appsrc":
                run_appsrc("pipeline_api", clip)
            elif sys.argv[1] == "pipeline_sr_cloud_signal":
                run_cloud_signal(clip, config, tmp)
            elif sys.argv[1] in {"flow_sr_kafka", "pipeline_sr_kafka"}:
                run_live_kafka_sr(
                    "flow_api" if sys.argv[1] == "flow_sr_kafka" else "pipeline_api",
                    clip,
                    config,
                    tmp,
                )
            elif sys.argv[1] in {"flow_sr", "pipeline_sr"}:
                run_smart_record(
                    "flow_api" if sys.argv[1] == "flow_sr" else "pipeline_api", clip, config, tmp
                )
            elif sys.argv[1] == "pipeline_kafka":
                if not run_kafka(h264, config):
                    return 0
            elif sys.argv[1].startswith("flow"):
                run_flow(int(sys.argv[1][-1]), clip, config, out_dir)
            else:
                run_pipeline(int(sys.argv[1][-1]), clip, h264, config, out_dir, tmp)
        text = output.getvalue()
        counts = [line for line in text.splitlines() if line.startswith("Object Counter:")]
        expected = 16 if sys.argv[1] == "flow3" else 32 if sys.argv[1] == "pipeline3" else 8
        if sys.argv[1] in {"pipeline_sr_cloud_signal", "flow_sr_kafka", "pipeline_sr_kafka"}:
            print(text.strip())
            return 0
        if sys.argv[1] in {"flow_sr", "pipeline_sr"}:
            assert "Source recorded at:" in text, "smart-record completion callback missing"
            print(text.strip().splitlines()[-1])
            return 0
        if sys.argv[1] == "pipeline_kafka":
            print("pipeline_kafka: >=8 records sent and acknowledged, EOS reached")
            return 0
        if sys.argv[1] in {"flow_appsrc", "pipeline_appsrc"}:
            consumed = [line for line in text.splitlines() if line.startswith("consumed:")]
            generated = [line for line in text.splitlines() if line.startswith("generated:")]
            assert len(consumed) >= 8 and len(generated) >= 8, (
                f"{sys.argv[1]} transferred {len(consumed)} consumed / "
                f"{len(generated)} generated frames\n{text}"
            )
        elif sys.argv[1] not in {"flow5", "pipeline5"}:
            assert len(counts) >= expected, (
                f"{sys.argv[1]} printed {len(counts)} frame counts; wanted >= {expected}\n{text}"
            )
        if sys.argv[1] in {"flow4", "flow5", "pipeline4", "pipeline5"}:
            topic = "test5app" if sys.argv[1] in {"flow5", "pipeline5"} else "test4app"
            payload = out_dir / topic
            assert payload.is_file(), (
                f"{sys.argv[1]} produced no broker payload file; "
                f"broker dir={[p.name for p in out_dir.iterdir()]}\n{text}"
            )
            records = [json.loads(line) for line in payload.read_text().splitlines()]
            assert records and all(isinstance(record, dict) for record in records)
        print(f"{sys.argv[1]}: {len(counts)} frame counts, EOS reached")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
