#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Two-run Savant capture with the open IOU ll-lib-file.

Same gate as savant_parity_amd: runs when SAVANT_PARITY=1, skips otherwise.
SAVANT_TRACKER selects the nvtracker overlay inside test_two_run.py.
"""
from __future__ import annotations

import os
import runpy
from pathlib import Path

os.environ["SAVANT_TRACKER"] = "1"
runpy.run_path(str(Path(__file__).with_name("test_two_run.py")), run_name="__main__")
