#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run the unchanged Pipeline source in a forked child.

Python 3.14's default start method is forkserver. That child re-imports the
app without this process's LD_PRELOAD mapping, so the acceptance probe never
sees the pipeline. Fork keeps the probe, the plugin path, and PYTHONPATH.
"""

from __future__ import annotations

import multiprocessing
import runpy
import sys

multiprocessing.set_start_method("fork", force=True)


class _CheckingProcess(multiprocessing.Process):
    def join(self, timeout=None):
        super().join(timeout)
        if self.exitcode not in (0, None):
            raise SystemExit(self.exitcode)


multiprocessing.Process = _CheckingProcess
sys.argv = sys.argv[1:]
runpy.run_path(sys.argv[0], run_name="__main__")
