# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""cupy.cuda names the deepstream CuPy sample imports."""

from cupy.cuda.memory import MemoryPointer, UnownedMemory
from . import stream

__all__ = ["MemoryPointer", "UnownedMemory", "stream"]
