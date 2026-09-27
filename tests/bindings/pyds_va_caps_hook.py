# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Let unchanged upstream decodebin callbacks recognize the selected VA decoder.

VA may expose system-memory caps at uridecodebin's ghost pad. Only while an
upstream pad-added callback runs for a bin containing vah264dec do we satisfy
its NVIDIA-specific NVMM feature check. The negotiated caps are not modified.
"""

import threading

import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst  # noqa: E402

original_contains = Gst.CapsFeatures.contains
original_connect = Gst.Element.connect
callback_state = threading.local()


def va_decoder_selected(element):
    if not isinstance(element, Gst.Bin):
        return False
    children = element.iterate_recurse()
    while True:
        result, child = children.next()
        if result == Gst.IteratorResult.OK:
            factory = child.get_factory()
            if factory is not None and factory.get_name() == "vah264dec":
                return True
        elif result == Gst.IteratorResult.RESYNC:
            children.resync()
        else:
            return False


def contains(features, feature):
    if feature == "memory:NVMM" and (
        original_contains(features, "memory:VAMemory")
        or original_contains(features, "memory:DMABuf")
        or getattr(callback_state, "va_selected", False)
    ):
        return True
    return original_contains(features, feature)


def connect(element, signal, callback, *args):
    factory = element.get_factory()
    if signal == "pad-added" and factory is not None and factory.get_name() == "uridecodebin":

        def va_pad_added(*callback_args, _callback=callback):
            previous = getattr(callback_state, "va_selected", False)
            callback_state.va_selected = va_decoder_selected(element)
            try:
                return _callback(*callback_args)
            finally:
                callback_state.va_selected = previous

        callback = va_pad_added
    return original_connect(element, signal, callback, *args)


Gst.CapsFeatures.contains = contains
Gst.Element.connect = connect
