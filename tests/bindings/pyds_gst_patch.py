# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Gst monkeypatches for the sample hooks that survive gst-python's Gst.init.

The hooks run before the sample calls Gst.init. With gst-python's Gst
overrides installed, as a DeepStream Python environment has them, every Gst
method is a stub that raises NotInitialized until Gst.init, and Gst.init then
sets the real methods back on their classes. A replacement installed before
Gst.init is overwritten, and an original captured before it is the stub.

Use original() for the method being replaced, then replace(). Replacements of
one method chain in the order the hooks install them. original() resolves the
real method when it is called, and the chain is installed again after every
Gst.init.
"""

from gi.repository import Gst

_MARK = "_pyds_gst_patch"
_chains = {}
_real = {}


def _bind(attr, cls):
    return attr.__get__(None, cls) if hasattr(attr, "__get__") else attr


def _is_ours(attr):
    func = attr.__func__ if isinstance(attr, staticmethod) else attr
    return getattr(func, _MARK, False)


def _resolve_real(cls, name):
    """cls.name as the class defines or inherits it, without our replacements."""
    own = _real.get((cls, name))
    if own is not None:
        return _bind(own, cls)
    for klass in cls.__mro__[1:]:
        attr = klass.__dict__.get(name)
        if attr is not None and not _is_ours(attr):
            return _bind(attr, cls)
    raise AttributeError(f"{cls.__name__}.{name}")


def original(cls, name):
    """What the next replace(cls, name, ...) replaces, resolved at each call."""
    chain = _chains.setdefault((cls, name), [])
    index = len(chain)

    def call(*args, **kwargs):
        if index:
            return chain[index - 1][0](*args, **kwargs)
        return _resolve_real(cls, name)(*args, **kwargs)

    return call


def _install(cls, name):
    func, static = _chains[(cls, name)][-1]
    current = cls.__dict__.get(name)
    if current is not None and not _is_ours(current):
        # The class's own method; after Gst.init, the real one.
        _real[(cls, name)] = current
    setattr(cls, name, staticmethod(func) if static else func)


def replace(cls, name, func, static=False):
    """Set cls.name to func now and again after each Gst.init."""
    setattr(func, _MARK, True)
    _chains.setdefault((cls, name), []).append((func, static))
    _install(cls, name)


def _wrap_init(name):
    real = getattr(Gst, name)
    if getattr(real, _MARK, False):
        return

    def init(*args, **kwargs):
        result = real(*args, **kwargs)
        for (cls, method), chain in _chains.items():
            if chain:
                _install(cls, method)
        return result

    setattr(init, _MARK, True)
    setattr(Gst, name, init)


_wrap_init("init")
_wrap_init("init_check")
