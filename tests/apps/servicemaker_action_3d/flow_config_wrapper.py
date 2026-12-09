#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run the unchanged Flow source with reviewed open config paths only."""

from __future__ import annotations

import multiprocessing
import os
import runpy
import sys
from pathlib import Path

# Python 3.14 defaults to forkserver. The child would re-import the unmodified
# app and drop the open-config remap plus this process's LD_PRELOAD mapping.
multiprocessing.set_start_method("fork", force=True)


class _CheckingProcess(multiprocessing.Process):
    def join(self, timeout=None):
        super().join(timeout)
        if self.exitcode not in (0, None):
            raise SystemExit(self.exitcode)


multiprocessing.Process = _CheckingProcess

from pyservicemaker import Flow  # noqa: E402

CLOSED_PREFIX = "/opt/nvidia/deepstream/"
PREPROCESS_LITERAL = (
    "/opt/nvidia/deepstream/deepstream/sources/apps/sample_apps/"
    "deepstream-3d-action-recognition/config_preprocess_3d_custom.txt"
)
INFER_LITERAL = (
    "/opt/nvidia/deepstream/deepstream/sources/apps/sample_apps/"
    "deepstream-3d-action-recognition/config_infer_primary_3d_action.txt"
)


def remap(path: str, expected: str, environment: str) -> str:
    if path != expected:
        if path.startswith(CLOSED_PREFIX):
            raise RuntimeError(f"unreviewed closed-path Flow config: {path}")
        return path
    replacement = os.environ.get(environment)
    if not replacement or not Path(replacement).is_file() or replacement.startswith(CLOSED_PREFIX):
        raise RuntimeError(f"{environment} must point to a generated open config")
    return replacement


original_preprocess = Flow.preprocess
original_infer = Flow.infer


def open_preprocess(self, path, *args, **kwargs):
    return original_preprocess(
        self, remap(path, PREPROCESS_LITERAL, "SERVICEMAKER_ACTION_3D_OPEN_PREPROCESS_CONFIG"), *args, **kwargs
    )


def open_infer(self, path, *args, **kwargs):
    return original_infer(
        self, remap(path, INFER_LITERAL, "SERVICEMAKER_ACTION_3D_OPEN_INFER_CONFIG"), *args, **kwargs
    )


Flow.preprocess = open_preprocess
Flow.infer = open_infer
sys.argv = sys.argv[1:]
runpy.run_path(sys.argv[0], run_name="__main__")
