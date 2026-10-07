# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Unowned HIP pointer, matching cupy.cuda.UnownedMemory / MemoryPointer."""


class UnownedMemory:
    def __init__(self, ptr, size, owner):
        self.ptr = int(ptr)
        self.size = int(size)
        self.owner = owner
        if self.ptr == 0 or self.size < 1:
            raise ValueError("UnownedMemory needs a pointer and a size")


class MemoryPointer:
    def __init__(self, mem, offset):
        if not isinstance(mem, UnownedMemory):
            raise TypeError("MemoryPointer mem must be UnownedMemory")
        self.mem = mem
        self.offset = int(offset)
        if self.offset < 0 or self.offset >= mem.size:
            raise ValueError("MemoryPointer offset is outside the allocation")
        self.ptr = mem.ptr + self.offset
