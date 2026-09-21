# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""osd.Text / Color / Font names from DS 9.1 pyservicemaker samples."""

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
