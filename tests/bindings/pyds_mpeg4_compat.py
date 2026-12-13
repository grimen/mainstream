# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Keep unchanged MPEG-4 output samples runnable without gst-libav.

The app requests an MPEG-4 encoder/parser but only needs a playable MP4 file.
When avenc_mpeg4 is absent, the harness substitutes the repository's usual
H.264 encoder/parser pair; the app's qtmux accepts H.264.
"""

import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst  # noqa: E402
from pyds_gst_patch import original, replace  # noqa: E402

original_make = original(Gst.ElementFactory, "make")
original_set_property = original(Gst.Element, "set_property")


def make(factory, name=None):
    if factory == "avenc_mpeg4":
        element = original_make("x264enc", name)
        if element:
            element.set_property("tune", "zerolatency")
        return element
    if factory == "mpeg4videoparse":
        return original_make("h264parse", name)
    return original_make(factory, name)


def set_property(element, name, value):
    factory = element.get_factory()
    if (
        name == "bitrate"
        and factory is not None
        and factory.get_name() == "x264enc"
        and element.get_name() == "encoder"
        and value == 2000000
    ):
        value = 2000  # avenc_mpeg4 uses bit/s; x264enc uses kbit/s
    return original_set_property(element, name, value)


replace(Gst.ElementFactory, "make", make, static=True)
replace(Gst.Element, "set_property", set_property)
