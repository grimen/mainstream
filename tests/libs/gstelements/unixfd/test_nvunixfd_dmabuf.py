#!/usr/bin/env python3
"""AMD IPC contract: every frame crosses as DMA-BUF, without host staging."""

import os
import tempfile
from pathlib import Path


def main():
    if "1" not in (
        os.environ.get("UNIXFD_DMABUF_ENABLE_HARDWARE"),
        os.environ.get("MAINSTREAM_REQUIRE_AMD"),
    ):
        print("SKIP: DMA-BUF test requires explicit hardware opt-in")
        return
    import gi

    gi.require_version("Gst", "1.0")
    gi.require_version("GstApp", "1.0")
    gi.require_version("GstAllocators", "1.0")
    gi.require_version("GstVideo", "1.0")
    from gi.repository import Gst, GstAllocators, GstApp, GstVideo

    Gst.init(None)
    with tempfile.TemporaryDirectory(prefix="nvunixfd-dmabuf-") as tmp:
        sock = Path(tmp) / "ipc.sock"
        producer = Gst.parse_launch(
            "nvvideotestsrc num-buffers=12 ! "
            "video/x-raw(memory:NVMM),format=NV12,width=640,height=640,framerate=6/1 ! "
            f'nvunixfdsink socket-path="{sock}" sync=false'
        )
        consumer = Gst.parse_launch(
            f'nvunixfdsrc socket-path="{sock}" ! '
            "appsink name=sink sync=false max-buffers=24 drop=false"
        )
        try:
            producer.set_state(Gst.State.PLAYING)
            consumer.set_state(Gst.State.PLAYING)
            sink = consumer.get_by_name("sink")
            assert isinstance(sink, GstApp.AppSink)
            frames = 0
            dmabuf_frames = 0
            fd_targets = set()
            strides = set()
            for _ in range(14):
                sample = sink.try_pull_sample(5 * Gst.SECOND)
                if sample is None:
                    break
                frames += 1
                buffer = sample.get_buffer()
                video_meta = GstVideo.buffer_get_video_meta(buffer)
                assert video_meta is not None, "DMA-BUF plane layout was not received"
                assert video_meta.format == GstVideo.VideoFormat.NV12
                # The producer's surface layout, not a tightly packed one
                # derived from the caps: a device surface pitch is aligned.
                assert video_meta.n_planes == 2
                assert video_meta.stride[0] >= 640 and video_meta.stride[1] >= 640
                assert video_meta.offset[1] >= video_meta.stride[0] * 640
                strides.add((video_meta.stride[0], video_meta.offset[1]))
                is_dmabuf_frame = buffer.n_memory() > 0
                for i in range(buffer.n_memory()):
                    memory = buffer.peek_memory(i)
                    is_dmabuf_frame &= GstAllocators.is_dmabuf_memory(memory)
                    if GstAllocators.is_fd_memory(memory):
                        fd = GstAllocators.fd_memory_get_fd(memory)
                        fd_targets.add(os.readlink(f"/proc/self/fd/{fd}"))
                dmabuf_frames += is_dmabuf_frame

            def eos_or_error(pipeline):
                msg = pipeline.get_bus().timed_pop_filtered(
                    2 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR
                )
                return bool(msg and msg.type == Gst.MessageType.EOS)

            producer_eos = eos_or_error(producer)
            consumer_eos = eos_or_error(consumer)
            print(
                f"frames={frames} dmabuf_frames={dmabuf_frames} "
                f"fd_targets={sorted(fd_targets)} layouts={sorted(strides)} "
                f"producer_eos={producer_eos} consumer_eos={consumer_eos}"
            )
            assert frames == 12, "expected exactly 12 device frames"
            assert producer_eos and consumer_eos, "both pipelines must reach EOS"
            assert dmabuf_frames == frames, "host memory crossed the IPC socket"
        finally:
            consumer.set_state(Gst.State.NULL)
            producer.set_state(Gst.State.NULL)


if __name__ == "__main__":
    main()
