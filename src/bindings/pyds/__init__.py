# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Expose mainstream's shared pyds_lite binding under the official pyds name.

The event-message views live in this compatibility package until they can be
folded into the common ctypes module. Attach those API names to the shared
module so imports through either name keep one implementation and registry.
"""

import sys as _sys

import pyds_lite as _impl

from . import _schema as _schema
from . import _suite_meta as _suite_meta

_exports = {
    name
    for name in dir(_impl)
    if not name.startswith("_") and not isinstance(getattr(_impl, name), type(_schema))
}
_exports.update(
    name
    for name in dir(_schema)
    if not name.startswith("_") and not isinstance(getattr(_schema, name), type(_schema))
)
_exports.update(_suite_meta.__all__)
_impl._schema = _schema
for _name in _exports:
    if hasattr(_schema, _name):
        setattr(_impl, _name, getattr(_schema, _name))
    if hasattr(_suite_meta, _name):
        setattr(_impl, _name, getattr(_suite_meta, _name))
_impl.__all__ = sorted(_exports)
_sys.modules[__name__] = _impl
