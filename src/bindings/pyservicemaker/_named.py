# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Resolve a dotted Python name to a custom probe or factory object."""

from __future__ import annotations

import importlib


def resolve_named(spec):
    """Import ``module.attr`` and construct a class. Unknown names return None."""
    if not isinstance(spec, str) or "." not in spec:
        return None
    module_name, _, attr = spec.rpartition(".")
    if not module_name or not attr:
        return None
    try:
        module = importlib.import_module(module_name)
    except Exception:
        return None
    obj = getattr(module, attr, None)
    if obj is None:
        return None
    if isinstance(obj, type):
        try:
            return obj()
        except Exception:
            return None
    return obj
