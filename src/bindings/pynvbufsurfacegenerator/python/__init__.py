# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from .pynvbufsurfacegenerator import NvBufSurfaceGenerator as _Native


class NvBufSurfaceGenerator(_Native):
    def __init__(self, caps, gpu_id, memory_type):
        super().__init__(hash(caps), gpu_id, memory_type)

    def create_surface(self, buffer):
        return super().create_surface(hash(buffer))
