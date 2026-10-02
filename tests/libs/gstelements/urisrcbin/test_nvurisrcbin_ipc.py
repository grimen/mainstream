#!/usr/bin/env python3
"""#650 contract: ipc:// reaches the raw Unix FD source and delivers EOS."""

import tempfile
from pathlib import Path


def main():
    import gi

    gi.require_version("Gst", "1.0")
    gi.require_version("GstApp", "1.0")
    from gi.repository import Gst, GstApp

    Gst.init(None)
    with tempfile.TemporaryDirectory(prefix="nvurisrcbin-ipc-") as tmp:
        sock = Path(tmp) / "ipc.sock"
        producer = Gst.parse_launch(
            "videotestsrc num-buffers=4 ! "
            "video/x-raw,format=NV12,width=64,height=64,framerate=4/1 ! "
            f'nvunixfdsink socket-path="{sock}" sync=false')
        consumer = Gst.parse_launch(
            f'nvurisrcbin uri="ipc://{sock}" ! '
            "appsink name=sink sync=false max-buffers=8 drop=false")
        try:
            producer.set_state(Gst.State.PLAYING)
            consumer.set_state(Gst.State.PLAYING)
            sink = consumer.get_by_name("sink")
            assert isinstance(sink, GstApp.AppSink)
            frames = 0
            for _ in range(6):
                if sink.try_pull_sample(3 * Gst.SECOND) is None:
                    break
                frames += 1

            def reached_eos(pipeline):
                msg = pipeline.get_bus().timed_pop_filtered(
                    2 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR)
                return bool(msg and msg.type == Gst.MessageType.EOS)

            producer_eos = reached_eos(producer)
            consumer_eos = reached_eos(consumer)
            print(f"frames={frames} producer_eos={producer_eos} consumer_eos={consumer_eos}")
            assert frames == 4 and producer_eos and consumer_eos
        finally:
            consumer.set_state(Gst.State.NULL)
            producer.set_state(Gst.State.NULL)


if __name__ == "__main__":
    main()
