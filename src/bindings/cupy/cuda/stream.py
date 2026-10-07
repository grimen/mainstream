# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Null HIP stream. The sample synchronizes after the in-place channel write."""

class Stream:
    def __init__(self, null=False):
        self.null = bool(null)

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        del exc_type, exc, tb
        return False

    def synchronize(self):
        from cupy import _sync

        _sync()
