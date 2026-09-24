# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""osd.Text / Rect / Line / Color / Font names from DS 9.1 pyservicemaker samples + docs."""

from __future__ import annotations


class Color:
    def __init__(self, red=0.0, green=0.0, blue=0.0, alpha=1.0):
        self.red = float(red)
        self.green = float(green)
        self.blue = float(blue)
        self.alpha = float(alpha)
        # NVIDIA samples also index as Color(r, g, b, a) positional.
        self.r = self.red
        self.g = self.green
        self.b = self.blue
        self.a = self.alpha


class FontFamily:
    Serif = "Serif"
    Sans = "Sans"
    Mono = "Mono"


class Font:
    def __init__(self):
        self.name = FontFamily.Serif
        self.size = 12
        self.color = Color(1.0, 1.0, 1.0, 1.0)


class Text:
    def __init__(self):
        self.display_text = b""
        self.x_offset = 0
        self.y_offset = 0
        self.font = Font()
        self.set_bg_color = False
        self.bg_color = Color(0.0, 0.0, 0.0, 1.0)


class Rect:
    """DisplayMetadata.add_rect / ObjectMetadata.rect_params shape (NvOSD_RectParams)."""

    def __init__(self):
        self.left = 0.0
        self.top = 0.0
        self.width = 0.0
        self.height = 0.0
        self.border_width = 0
        self.border_color = Color(1.0, 0.0, 0.0, 1.0)
        self.has_bg_color = False
        self.bg_color = Color(0.0, 0.0, 0.0, 0.0)


class Line:
    """DisplayMetadata.add_line shape (NvOSD_LineParams)."""

    def __init__(self):
        self.x1 = 0
        self.y1 = 0
        self.x2 = 0
        self.y2 = 0
        self.width = 1
        self.color = Color(1.0, 1.0, 1.0, 1.0)


class EventHandler:
    """Headless-compatible OSD event handler used by the test5 sample."""

    def __init__(self, osd, tiler, renderer):
        self.osd = osd
        self.tiler = tiler
        self.renderer = renderer
        self.started = False

    def start(self):
        self.started = True
