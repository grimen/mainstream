# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Mainstream's ``pyds`` import for unmodified DeepStream Python apps.

The implementation currently lives in :mod:`pyds_lite`. Keep its classes and
module state shared rather than copying them into a second binding surface.
"""

from types import ModuleType

import pyds_lite as _impl
from . import _schema

__all__ = sorted({
    name for module in (_impl, _schema) for name in dir(module)
    if not name.startswith("_") and not isinstance(getattr(module, name), ModuleType)
})


def __getattr__(name):
    if hasattr(_impl, name):
        return getattr(_impl, name)
    return getattr(_schema, name)


def __dir__():
    return sorted(set(globals()) | set(dir(_impl)) | set(dir(_schema)))
