# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Keep upstream RTSP publication samples running without the server typelib.

The harness checks their real local UDP RTP output. This stand-in only supplies
the RTSPServer/RTSPMediaFactory configuration API used by the samples.
"""

from types import SimpleNamespace

import gi
import gi.repository as repository

original_require_version = gi.require_version
gi.require_version("Gst", "1.0")
from gi.repository import Gst  # noqa: E402
from pyds_gst_patch import original, replace  # noqa: E402

original_set_property = original(Gst.Element, "set_property")
original_make = original(Gst.ElementFactory, "make")


def require_version(namespace, version):
    if namespace != "GstRtspServer":
        return original_require_version(namespace, version)
    if version != "1.0":
        raise ValueError(f"unsupported GstRtspServer version {version}")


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


def make(factory, name=None):
    element = original_make(factory, name)
    if factory == "x264enc" and name == "encoder" and element:
        element.set_property("tune", "zerolatency")
    return element


class RTSPServer:
    def __init__(self):
        self.props = SimpleNamespace(service="8554")

    @classmethod
    def new(cls):
        return cls()

    def attach(self, _context):
        return 1

    def get_mount_points(self):
        return self

    def add_factory(self, _mount, _factory):
        return None


class RTSPMediaFactory:
    @classmethod
    def new(cls):
        return cls()

    def set_launch(self, launch):
        self.launch = launch

    def set_shared(self, shared):
        self.shared = shared


gi.require_version = require_version
replace(Gst.Element, "set_property", set_property)
replace(Gst.ElementFactory, "make", make, static=True)
repository.GstRtspServer = SimpleNamespace(RTSPServer=RTSPServer, RTSPMediaFactory=RTSPMediaFactory)
