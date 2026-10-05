# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Flow API: batch_capture / inject / infer / render from DS 9.1 docs."""

from __future__ import annotations

import socket
import threading
from enum import IntEnum
from pathlib import Path
from urllib.parse import urlparse

from . import _gst
from .buffer import BufferRetriever, Feeder, Receiver
from .pipeline import Pipeline
from .probe import Probe


class RenderMode(IntEnum):
    DISPLAY = 0
    DISCARD = 1
    STREAM = 2


class MediaType(IntEnum):
    VIDEO = 0
    AUDIO = 1


class Flow:
    def __init__(self, pipeline: Pipeline, streams=None, parent: Flow | None = None):
        # The stock TAO hook does Flow(pipeline, streams=[name], parent=self)
        # and then keeps calling infer/track/render on that object.
        self.pipeline = pipeline
        if parent is None:
            self._sources: list[str] = []
            self._tail: str | None = None
            self._mux: str | None = None
            self._ended = False
            self._infer_n = 0
            self._unique = 0
            self._hint_w = 1920
            self._hint_h = 1080
            self._fork: str | None = None
            self._media_type = MediaType.VIDEO
            self.rtsp_url = ""
            self._rtsp_loop = None
            self._rtsp_thread = None
        else:
            self._sources = list(parent._sources)
            self._tail = parent._tail
            self._mux = parent._mux
            self._ended = False
            self._infer_n = parent._infer_n
            self._unique = parent._unique
            self._hint_w = parent._hint_w
            self._hint_h = parent._hint_h
            self._fork = parent._fork
            self._media_type = parent._media_type
            self.rtsp_url = parent.rtsp_url
            self._rtsp_loop = parent._rtsp_loop
            self._rtsp_thread = parent._rtsp_thread
        if streams:
            last = streams[-1]
            if isinstance(last, str) and last:
                self._tail = last

    @property
    def _pipeline(self):
        """Alias used by the unmodified TAO ``flow_cls_hook``."""
        return self.pipeline

    @property
    def _streams(self):
        """Element the TAO hook links from. Tracks ``_tail``."""
        if self._tail:
            return [self._tail]
        return []

    @_streams.setter
    def _streams(self, value):
        if not value:
            self._tail = None
            return
        last = value[-1]
        if isinstance(last, str):
            self._tail = last

    def _uname(self, prefix: str) -> str:
        # Unique per pipeline: forked Flows share one gst bin.
        while True:
            self._unique += 1
            name = f"{prefix}_{self._unique}"
            if self.pipeline.find(name) is None:
                return name

    def _at_fork(self) -> bool:
        return self._fork is not None and self._tail == self._fork

    def _link_tail(self, name: str):
        """Link the current tail to ``name``; at a fork point, branch via tee → queue."""
        if not self._tail:
            return
        if self._at_fork():
            queue = self._uname("fork_queue")
            self.pipeline.add("queue", queue)
            self.pipeline.link(self._fork, queue)
            self.pipeline.link(queue, name)
            return
        if self._media_type == MediaType.AUDIO and self._tail in self._sources:
            self.pipeline.link((self._tail, name), ("asrc_%u", ""))
        else:
            self.pipeline.link(self._tail, name)

    def _end_branch(self, from_fork: bool):
        """Terminal op done. On a forked flow, rewind to the tee for the next branch."""
        self._ended = True
        if from_fork:
            self._tail = self._fork

    def capture(self, inputs=None, source_manager=None, media_types=None, **kwargs):
        _ = source_manager
        if media_types is not None:
            selected = (
                media_types if isinstance(media_types, (list, tuple, set)) else (media_types,)
            )
            # A mixed source starts on video; select(MediaType.AUDIO) can choose
            # its audio pad before a downstream branch is built.
            self._media_type = (
                MediaType.AUDIO if list(selected) == [MediaType.AUDIO] else MediaType.VIDEO
            )
        uris = _as_uri_list(inputs)
        for uri in uris:
            self._add_uri_source(uri, kwargs)
        if self._sources:
            self._tail = self._sources[-1]
        return self

    def batch_capture(self, inputs=None, smart_record_config=None, media_types=None, **kwargs):
        record_config = kwargs.pop("record_config", smart_record_config)
        source_config = None
        if isinstance(inputs, str) and inputs.endswith((".yml", ".yaml")):
            from . import SourceConfig

            source_config = SourceConfig().load(inputs)
        uris = _as_uri_list(inputs)
        width = int(kwargs.pop("width", 1280))
        height = int(kwargs.pop("height", 720))
        batch_size = int(kwargs.pop("batch_size", max(len(uris), 1)))
        timeout = int(kwargs.pop("batched_push_timeout", 33000))
        mux_props = {
            "batch-size": batch_size,
            "width": width,
            "height": height,
            "batched-push-timeout": timeout,
        }
        for key in (
            "gpu_id",
            "buffer_pool_size",
            "drop_pipeline_eos",
            "live_source",
            "file_loop",
            "no_pipeline_eos",
        ):
            if key in kwargs:
                mux_props[key] = kwargs.pop(key)
        record_props = {}
        if record_config is not None and record_config.recording_type in ("local", "cloud"):
            record_props = {
                "smart-record": 2 if record_config.recording_type == "local" else 1,
                "smart-rec-cache": getattr(record_config, "rec_cache", 20),
                "smart-rec-container": getattr(record_config, "rec_container", 0),
                "smart-rec-dir-path": getattr(record_config, "rec_dir_path", "."),
                "smart-rec-mode": getattr(record_config, "rec_mode", 0),
            }
        self.capture(uris, media_types=media_types, **kwargs, **record_props)
        if record_config is not None and record_config.recording_type == "cloud":
            from . import CommonFactory

            controller = CommonFactory.create("smart_recording_action", "sr_controller")
            controller.set(
                {
                    "proto-lib": getattr(record_config, "proto_lib", ""),
                    "conn-str": getattr(record_config, "conn_str", "localhost;9092"),
                    "msgconv-config-file": getattr(record_config, "msgconv_config_file", ""),
                    "proto-config-file": getattr(record_config, "proto_config_file", ""),
                    "topic-list": getattr(record_config, "topic_list", "sr-test"),
                }
            )
            for src in self._sources:
                controller.attach("start-sr", self.pipeline[src].gst)
                controller.attach("stop-sr", self.pipeline[src].gst)
            self.pipeline._record_controllers.append(controller)
        if source_config is not None:
            for sensor, src in zip(source_config.sensor_list, self._sources):
                if sensor.sensor_id:
                    self.pipeline._source_aliases[sensor.sensor_id] = src
        mux = "mux" if self.pipeline.find("mux") is None else self._uname("mux")
        self.pipeline.add("nvstreammux", mux, mux_props)
        self._mux = mux
        for src in self._sources:
            self._link_source_to_mux(src, mux)
        self._tail = mux
        return self

    def inject(self, providers):
        Gst = _gst.ensure_gst()
        for provider in providers:
            name = self._uname("inject")
            fmt = getattr(provider, "format", "RGB") or "RGB"
            width = int(getattr(provider, "width", 320) or 320)
            height = int(getattr(provider, "height", 240) or 240)
            fps = int(getattr(provider, "framerate", 30) or 30)
            caps = f"video/x-raw,format={fmt},width={width},height={height},framerate={fps}/1"
            props = {
                "caps": caps,
                "format": Gst.Format.TIME,
                "is-live": False,
                "do-timestamp": False,
                "block": True,
                "max-bytes": max(width * height * 4 * 8, 1),
            }
            self.pipeline.add("appsrc", name, props)
            self.pipeline.attach(name, Feeder(name + "_feeder", provider))
            self._sources.append(name)
            self._tail = name
            self._hint_w = width
            self._hint_h = height
        return self

    def batch(self, **kwargs):
        if self._mux:
            return self
        width = int(kwargs.pop("width", self._hint_w))
        height = int(kwargs.pop("height", self._hint_h))
        batch_size = int(kwargs.pop("batch_size", max(len(self._sources), 1)))
        mux = "mux" if self.pipeline.find("mux") is None else self._uname("mux")
        self.pipeline.add(
            "nvstreammux",
            mux,
            {
                "batch-size": batch_size,
                "width": width,
                "height": height,
                "batched-push-timeout": int(kwargs.pop("batched_push_timeout", 33000)),
                **kwargs,
            },
        )
        self._mux = mux
        for src in self._sources:
            self._link_source_to_mux(src, mux)
        self._tail = mux
        return self

    def infer(self, config=None, with_triton=False, **kwargs):
        if config is None:
            config = kwargs.pop("config_file_path", None)
        audio = self._media_type == MediaType.AUDIO
        if audio and with_triton:
            raise ValueError("audio inference uses nvinferaudio, not nvinferserver")
        factory = "nvinferaudio" if audio else ("nvinferserver" if with_triton else "nvinfer")
        name = "infer" if self.pipeline.find("infer") is None else self._uname("infer")
        props = (
            {key.replace("_", "-"): value for key, value in kwargs.items()}
            if audio
            else dict(kwargs)
        )
        audio_caps = props.pop("audio-caps", None) if audio else None
        if config:
            props["config-file-path"] = config
        if not self._mux and self._sources:
            self.batch()
        if audio_caps:
            # Mux output is NvBufAudio in NVMM. The sample supplies ordinary
            # audio/x-raw caps for its desired rate; preserve that constraint
            # while advertising the mux output's memory feature.
            caps = str(audio_caps)
            if caps.startswith("audio/x-raw,"):
                caps = caps.replace("audio/x-raw,", "audio/x-raw(memory:NVMM),", 1)
            caps_name = self._uname("audio_caps")
            self.pipeline.add("capsfilter", caps_name, {"caps": caps})
            self._link_tail(caps_name)
            self._tail = caps_name
        self.pipeline.add(factory, name, props)
        self._link_tail(name)
        self._tail = name
        self._infer_n += 1
        return self

    def track(self, **kwargs):
        name = self._uname("track")
        # TAO apps always pass ll_config_file / ll_lib_file. A yaml that omits
        # them yields None, and nvtracker has no GObject value for that.
        props = {key: value for key, value in kwargs.items() if value is not None}
        self.pipeline.add("nvtracker", name, props)
        self._link_tail(name)
        self._tail = name
        return self

    def analyze(self, config_file_path, **kwargs):
        name = self._uname("analytics")
        props = dict(kwargs)
        props["config-file"] = config_file_path
        self.pipeline.add("nvdsanalytics", name, props)
        self._link_tail(name)
        self._tail = name
        return self

    def attach(self, what=None, name="", tips="", properties=None, **kwargs):
        if what is None:
            what = kwargs.get("what")
        target = self._tail
        if target is None:
            return self
        if isinstance(what, Probe):
            self.pipeline.attach(target, what, name=name, tips=tips or "src")
            return self
        if isinstance(what, str):
            self.pipeline.attach(target, what, name=name, tips=tips, properties=properties)
            return self
        return self

    def retrieve(self, retriever: BufferRetriever, **kwargs):
        from_fork = self._at_fork()
        _ = kwargs
        # Convert device-backed mux output to RGBA, then finish in host RGB
        # for the public retriever. This also works with host-backed mux frames.
        convert = self._uname("retrieve_convert")
        self.pipeline.add("nvvideoconvert", convert)
        self._link_tail(convert)
        self._tail = convert
        rgba_caps = self._uname("retrieve_rgba")
        self.pipeline.add("capsfilter", rgba_caps, {"caps": "video/x-raw,format=RGBA"})
        self._link_tail(rgba_caps)
        self._tail = rgba_caps
        rgb_convert = self._uname("retrieve_rgb_convert")
        self.pipeline.add("videoconvert", rgb_convert)
        self._link_tail(rgb_convert)
        self._tail = rgb_convert
        rgb_caps = self._uname("retrieve_rgb")
        self.pipeline.add("capsfilter", rgb_caps, {"caps": "video/x-raw,format=RGB"})
        self._link_tail(rgb_caps)
        self._tail = rgb_caps
        name = "sink" if self.pipeline.find("sink") is None else self._uname("sink")
        self.pipeline.add("appsink", name, {"emit-signals": True, "sync": False})
        self._link_tail(name)
        self.pipeline.attach(name, Receiver(name + "_rx", retriever))
        self._tail = name
        self._end_branch(from_fork)
        return self

    def render(self, mode=None, enable_osd=True, **kwargs):
        from_fork = self._at_fork()
        if mode is None:
            mode = kwargs.pop("mode", RenderMode.DISPLAY)
        if mode == RenderMode.STREAM and self._media_type != MediaType.AUDIO:
            return self._render_stream(from_fork, kwargs)
        if self._media_type == MediaType.AUDIO:
            audio_sink = kwargs.pop("audio_sink", "autoaudiosink")
            sink_name = "sink" if self.pipeline.find("sink") is None else self._uname("sink")
            sink_props = dict(kwargs)
            if mode == RenderMode.DISCARD or not _gst.have_factory(audio_sink):
                factory = "fakesink"
                sink_props.setdefault("sync", False)
            else:
                factory = audio_sink
            self.pipeline.add(factory, sink_name, sink_props)
            self._link_tail(sink_name)
            self._tail = sink_name
            self._end_branch(from_fork)
            return self
        view_width = kwargs.pop("width", None)
        view_height = kwargs.pop("height", None)
        if not self._mux and self._sources:
            self.batch(
                width=view_width or self._hint_w,
                height=view_height or self._hint_h,
            )
        self._link_source_converts()
        if self._tail and _gst.have_factory("nvvideoconvert"):
            conv = self._uname("conv")
            self.pipeline.add("nvvideoconvert", conv)
            self._link_tail(conv)
            self._tail = conv
        if enable_osd and _gst.have_factory("nvdsosd"):
            osd = "osd" if self.pipeline.find("osd") is None else self._uname("osd")
            osd_props = {"process-mode": 0}
            self.pipeline.add("nvdsosd", osd, osd_props)
            self._link_tail(osd)
            self._tail = osd
        sink_name = "sink" if self.pipeline.find("sink") is None else self._uname("sink")
        sink_props = dict(kwargs)
        if mode == RenderMode.DISCARD or not _display_sink_available():
            factory = "fakesink"
            sink_props.setdefault("sync", False)
        elif _gst.have_factory("nveglglessink"):
            factory = "nveglglessink"
        elif _gst.have_factory("autovideosink"):
            factory = "autovideosink"
        else:
            factory = "fakesink"
            sink_props.setdefault("sync", False)
        if factory in ("nveglglessink", "nv3dsink"):
            if view_width is not None:
                sink_props["window-width"] = int(view_width)
            if view_height is not None:
                sink_props["window-height"] = int(view_height)
        self.pipeline.add(factory, sink_name, sink_props)
        self._link_tail(sink_name)
        self._tail = sink_name
        self._end_branch(from_fork)
        return self

    def encode(self, dest, **kwargs):
        """Encode with x264enc and write an MP4, not a raw filesink."""
        from_fork = self._at_fork()
        bitrate = int(kwargs.pop("bitrate", 512))
        if not _gst.have_factory("x264enc") or not _gst.have_factory("mp4mux"):
            raise RuntimeError("Flow.encode needs x264enc and mp4mux")
        enc = self._uname("enc")
        parse = self._uname("h264parse")
        mux = self._uname("mp4mux")
        sink = self._uname("filesink")
        self.pipeline.add("x264enc", enc, {"bitrate": bitrate, "key-int-max": 15})
        self._link_tail(enc)
        self.pipeline.add("h264parse", parse)
        self.pipeline.link(enc, parse)
        self.pipeline.add("mp4mux", mux)
        self.pipeline.link(parse, mux)
        self.pipeline.add("filesink", sink, {"location": str(dest), "sync": False})
        self.pipeline.link(mux, sink)
        self._tail = sink
        self._end_branch(from_fork)
        return self

    def add_source(self, uri, **kwargs):
        """Add another URI source. Link it into the mux when one already exists."""
        before = len(self._sources)
        self._add_uri_source(str(uri), kwargs)
        if self._mux:
            for src in self._sources[before:]:
                self._link_source_to_mux(src, self._mux)
        return self

    def fork(self):
        """Insert a tee after the current tail (DS: parallel render/encode/publish).

        Each later op on the returned Flow branches off the tee through its own
        queue. Terminal ops (render/encode/retrieve/publish) rewind to the tee,
        so ``f = flow.fork(); f.render(...); f.encode(...)`` builds two branches.
        """
        if self._tail is None:
            raise RuntimeError("Flow.fork: nothing upstream to fork")
        if self._at_fork():
            tee = self._fork
        else:
            tee = self._uname("tee")
            self.pipeline.add("tee", tee)
            self._link_tail(tee)
        forked = Flow(self.pipeline)
        forked._unique = self._unique
        forked._mux = self._mux
        forked._hint_w = self._hint_w
        forked._hint_h = self._hint_h
        forked._media_type = self._media_type
        forked._tail = tee
        forked._fork = tee
        # Sources are already wired into the tee; a branch must not re-batch them.
        forked._sources = []
        return forked

    def select(self, media_type=None, originator=None):
        _ = originator
        if media_type is not None:
            self._media_type = MediaType(media_type)
        return self

    def decode(self):
        if self._tail and _gst.have_factory("nvv4l2decoder"):
            name = self._uname("dec")
            self.pipeline.add("nvv4l2decoder", name)
            self._link_tail(name)
            self._tail = name
        return self

    def publish(self, **kwargs):
        """Publish frame metadata through msgconv and the broker sink.

        The public Flow sample calls this with Service Maker keyword names,
        while the portable GStreamer elements expose the shorter DS property
        names. The file/memory adapter does not load a protocol library.
        """
        from_fork = self._at_fork()
        conn_str = kwargs.get("msg_broker_conn_str", kwargs.get("conn_str", "mem:"))
        topic = kwargs.get("topic", "test")
        conv_props = {"msg2p-newapi": True, "frame-interval": 1}
        config = kwargs.get("msg_conv_config")
        if config:
            conv_props["config"] = config
        conv = self._uname("msgconv")
        broker = self._uname("msgbroker")
        self.pipeline.add("nvmsgconv", conv, conv_props)
        self._link_tail(conv)
        self.pipeline.add(
            "nvmsgbroker",
            broker,
            {"conn-str": conn_str, "topic": topic, "dummy": False},
        )
        self.pipeline.link(conv, broker)
        self._tail = broker
        self._end_branch(from_fork)
        return self

    def preprocess(self, config_file, **kwargs):
        name = self._uname("pre")
        props = dict(kwargs)
        props["config-file"] = config_file
        self.pipeline.add("nvdspreprocess", name, props)
        self._link_tail(name)
        self._tail = name
        return self

    def _render_stream(self, from_fork, kwargs):
        """H.264 RTP to a loopback udpsink, republished by GstRtspServer."""
        if not _gst.have_factory("x264enc") or not _gst.have_factory("rtph264pay"):
            raise RuntimeError("RenderMode.STREAM needs x264enc and rtph264pay")
        udp_port = int(kwargs.pop("udp_port", 0) or _free_port())
        rtsp_port = int(kwargs.pop("rtsp_port", 0) or _free_port())
        enc = self._uname("enc")
        parse = self._uname("h264parse")
        pay = self._uname("pay")
        sink = self._uname("udpsink")
        self.pipeline.add("x264enc", enc, {"bitrate": 512, "key-int-max": 15})
        self._link_tail(enc)
        self.pipeline.add("h264parse", parse, {"config-interval": 1})
        self.pipeline.link(enc, parse)
        self.pipeline.add("rtph264pay", pay, {"pt": 96, "config-interval": 1})
        self.pipeline.link(parse, pay)
        self.pipeline.add(
            "udpsink",
            sink,
            {"host": "127.0.0.1", "port": udp_port, "sync": False, "async": False},
        )
        self.pipeline.link(pay, sink)
        self._tail = sink
        self._start_rtsp(udp_port, rtsp_port)
        self.rtsp_url = f"rtsp://127.0.0.1:{rtsp_port}/ds"
        self._end_branch(from_fork)
        return self

    def _start_rtsp(self, udp_port, rtsp_port):
        ready = threading.Event()
        error = []

        def run():
            try:
                import gi

                gi.require_version("GstRtspServer", "1.0")
                from gi.repository import GLib, GstRtspServer

                server = GstRtspServer.RTSPServer()
                server.set_address("127.0.0.1")
                server.set_service(str(rtsp_port))
                factory = GstRtspServer.RTSPMediaFactory()
                factory.set_launch(
                    f"( udpsrc port={udp_port} "
                    'caps="application/x-rtp,media=video,clock-rate=90000,'
                    'encoding-name=H264,payload=96" '
                    "! rtph264depay ! rtph264pay name=pay0 pt=96 )"
                )
                factory.set_shared(True)
                server.get_mount_points().add_factory("/ds", factory)
                server.attach(None)
                self._rtsp_server = server
                loop = GLib.MainLoop()
                self._rtsp_loop = loop
                ready.set()
                loop.run()
            except Exception as exc:  # noqa: BLE001 — surfaced to the caller
                error.append(exc)
                ready.set()

        self._rtsp_thread = threading.Thread(target=run, name="psm-rtsp", daemon=True)
        self._rtsp_thread.start()
        if not ready.wait(5):
            raise RuntimeError("RTSP server did not start")
        if error:
            raise RuntimeError(f"RTSP server failed: {error[0]}")

    def __call__(self, timeout_s: float = 120.0):
        if not self._ended:
            self.render(mode=RenderMode.DISCARD, sync=False)
        self.pipeline.start().wait(timeout_s=timeout_s)
        return self

    def _add_uri_source(self, uri: str, kwargs: dict):
        name = self._uname("src")
        gst_uri = _as_gst_uri(uri)
        if _gst.have_factory("nvurisrcbin"):
            props = {"uri": gst_uri}
            if self._media_type == MediaType.AUDIO:
                props["disable-audio"] = False
            if "gpu_id" in kwargs:
                props["gpu-id"] = kwargs["gpu_id"]
            if "file_loop" in kwargs:
                props["file-loop"] = kwargs["file_loop"]
            for key in (
                "smart-record",
                "smart-rec-cache",
                "smart-rec-container",
                "smart-rec-dir-path",
                "smart-rec-mode",
            ):
                if key in kwargs:
                    props[key] = kwargs[key]
            self.pipeline.add("nvurisrcbin", name, props)
            self._sources.append(name)
            self._tail = name
            return
        path = _uri_to_path(gst_uri)
        self.pipeline.add("filesrc", name, {"location": path})
        last = name
        if path.endswith((".h264", ".264", ".h265", ".hevc")) and _gst.have_factory("h264parse"):
            parser = self._uname("parser")
            self.pipeline.add("h264parse", parser)
            self.pipeline.link(last, parser)
            last = parser
        if _gst.have_factory("nvv4l2decoder"):
            dec = self._uname("dec")
            self.pipeline.add("nvv4l2decoder", dec)
            self.pipeline.link(last, dec)
            last = dec
        elif _gst.have_factory("decodebin"):
            dec = self._uname("decodebin")
            self.pipeline.add("decodebin", dec)
            self.pipeline.link(last, dec)
            last = dec
        self._sources.append(last)
        self._tail = last

    def _link_source_to_mux(self, src: str, mux: str):
        """Normalize media on the selected source pad before the mux."""
        el = self.pipeline.find(src)
        if self._media_type == MediaType.AUDIO:
            queue = self._uname("audio_queue")
            conv = self._uname("audio_convert")
            resample = self._uname("audio_resample")
            self.pipeline.add("queue", queue)
            self.pipeline.add("audioconvert", conv)
            self.pipeline.add("audioresample", resample)
            if el is not None and el.factory_name == "nvurisrcbin":
                self.pipeline.link((src, queue), ("asrc_%u", ""))
            else:
                self.pipeline.link(src, queue)
            self.pipeline.link(queue, conv, resample)
            self.pipeline.link((resample, mux), ("", "sink_%u"))
            return
        fmt = ""
        if el is not None:
            try:
                caps = el.get("caps")
                if caps is not None:
                    fmt = caps.to_string() if hasattr(caps, "to_string") else str(caps)
            except Exception:  # noqa: BLE001
                fmt = ""
        if "format=RGB" in fmt or "format=(string)RGB" in fmt:
            conv = self._uname("preconv")
            self.pipeline.add("nvvideoconvert", conv)
            self.pipeline.link(src, conv)
            self.pipeline.link((conv, mux), ("", "sink_%u"))
            return
        self.pipeline.link((src, mux), ("", "sink_%u"))

    def _link_source_converts(self):
        if self._media_type == MediaType.AUDIO or self._mux or not self._sources:
            return
        if self._sources and self._tail in self._sources:
            src = self._tail
            if _gst.have_factory("nvvideoconvert"):
                conv = self._uname("preconv")
                self.pipeline.add("nvvideoconvert", conv)
                self.pipeline.link(src, conv)
                self._tail = conv


def _display_sink_available() -> bool:
    return _gst.have_factory("nveglglessink") or _gst.have_factory("autovideosink")


def _free_port() -> int:
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])
    finally:
        sock.close()


def _as_uri_list(inputs):
    if inputs is None:
        return []
    if isinstance(inputs, (list, tuple)):
        out = []
        for item in inputs:
            out.extend(_as_uri_list(item))
        return out
    text = str(inputs)
    if text.endswith((".yml", ".yaml")) and Path(text).is_file():
        return _uris_from_yaml(text)
    return [text]


def _uris_from_yaml(path: str) -> list[str]:
    try:
        import yaml
    except ImportError:
        return [path]
    data = yaml.safe_load(Path(path).read_text()) or {}
    uris = []
    for item in data.get("source-list") or []:
        if isinstance(item, dict) and item.get("uri"):
            uris.append(str(item["uri"]))
        elif isinstance(item, str):
            uris.append(item)
    return uris or [path]


def _as_gst_uri(uri: str) -> str:
    if "://" in uri:
        return uri
    return Path(uri).resolve().as_uri()


def _uri_to_path(uri: str) -> str:
    if "://" not in uri:
        return uri
    parsed = urlparse(uri)
    if parsed.scheme == "file":
        return parsed.path
    return uri
