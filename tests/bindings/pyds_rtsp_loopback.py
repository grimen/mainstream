# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Deliver the RTSP samples' RTP on loopback.

deepstream_test1_rtsp_out.py and the preprocess sample send RTP to the
multicast group 224.224.255.255:5400, and their RTSP media factory reads it
with "udpsrc port=5400", which joins no group. Where the multicast route
leaves through a network interface, no packet reaches that udpsrc, the media
never prepares and the server closes the client. The harness host-only test
sends the same RTP to 127.0.0.1:5400 instead; the RTSP server is unchanged.
"""

import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst  # noqa: E402
from pyds_gst_patch import original, replace  # noqa: E402

original_set_property = original(Gst.Element, "set_property")


def set_property(element, name, value):
    factory = element.get_factory()
    if (
        name == "host"
        and value == "224.224.255.255"
        and factory is not None
        and factory.get_name() == "udpsink"
    ):
        value = "127.0.0.1"
    return original_set_property(element, name, value)


replace(Gst.Element, "set_property", set_property)
