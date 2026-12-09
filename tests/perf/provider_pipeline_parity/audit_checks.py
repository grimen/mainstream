#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Checks shared by the evidence audits; they stay active under ``python -O``."""

import subprocess
import tempfile
from pathlib import Path, PurePosixPath


class AuditError(RuntimeError):
    """Archived evidence does not satisfy an audit requirement."""


def require(condition, *context):
    """Raise instead of ``assert``, which ``python -O`` and PYTHONOPTIMIZE remove."""
    if not condition:
        raise AuditError(" ".join(str(item) for item in context) or "audit requirement failed")


def declared_seconds(command, default=20):
    """Measurement length a follow-up controller was started with.

    The value comes from the recorded command line (``default`` is the
    controller's own default), never from the result it is used to check.
    """
    values = []
    for index, word in enumerate(command):
        if word == "--seconds":
            require(index + 1 < len(command), "--seconds has no value")
            values.append(command[index + 1])
        elif isinstance(word, str) and word.startswith("--seconds="):
            values.append(word.split("=", 1)[1])
    require(len(values) <= 1, "ambiguous --seconds in recorded command")
    if not values:
        return default
    require(values[0].isdecimal() and int(values[0]) > 0, "invalid --seconds:", values[0])
    return int(values[0])


def option_value(command, name):
    """The single value recorded for ``name`` in a controller command line."""
    positions = [index for index, word in enumerate(command) if word == name]
    require(
        len(positions) == 1 and positions[0] + 1 < len(command), "missing or repeated option:", name
    )
    return command[positions[0] + 1]


def archived_path(native, native_root):
    """Archive member path of a file recorded under the native experiment root."""
    native, native_root = PurePosixPath(native), PurePosixPath(native_root)
    require(
        native.is_absolute() and native_root.is_absolute() and ".." not in native.parts,
        "not a normalized native path:",
        native,
    )
    require(native.is_relative_to(native_root), native, "is outside", native_root)
    return str(native.relative_to(native_root))


def require_at(members, path, digest, what="file"):
    """Require ``digest`` at exactly ``path``; the same bytes elsewhere do not count."""
    path = str(path)
    require(path in members, what, "missing at", path)
    require(members[path] == digest, what, "digest mismatch at", path)


def resolve_commit(checkout, revision):
    """Full commit id for ``revision``, or None when the checkout does not hold it."""
    result = subprocess.run(
        ["git", "-C", str(checkout), "rev-parse", "--verify", "--quiet", revision + "^{commit}"],
        capture_output=True,
        text=True,
    )
    return result.stdout.strip() if result.returncode == 0 and result.stdout.strip() else None


def commit_closure(checkout, commit, trees, closure):
    """Apply ``closure`` to the given source trees exactly as stored in ``commit``."""
    with tempfile.TemporaryDirectory() as name:
        export = subprocess.Popen(
            ["git", "-C", str(checkout), "archive", "--format=tar", commit, *trees],
            stdout=subprocess.PIPE,
        )
        unpack = subprocess.run(["tar", "-xf", "-", "-C", name], stdin=export.stdout)
        export.stdout.close()
        require(
            export.wait() == 0 and unpack.returncode == 0, "cannot export source trees of", commit
        )
        return closure(Path(name))


def closure_differences(measured, committed):
    """Paths whose digest differs, or that only one of the two closures contains."""
    return sorted(
        path
        for path in measured.keys() | committed.keys()
        if measured.get(path) != committed.get(path)
    )
