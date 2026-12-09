#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Finite CPU process implementing the measurement-output contract for orchestration."""

import json
import sys
import time
from pathlib import Path

time.sleep(0.1)
start = time.monotonic_ns() // 1000
end = start + 1_000_000
Path(sys.argv[-2]).write_text(
    f"source,pts,started_us,ended_us,latency_us\n0,0,,{start + 100000},\n"
)
time.sleep(1.1)
print(
    "RESULT "
    + json.dumps(
        {
            "status": "complete",
            "sources": 1,
            "measured_seconds": 1,
            "offered_fps_per_source": 0,
            "measured_frames": 1,
            "pending_frames": 0,
            "identity_errors": 0,
            "invalid_metadata": 0,
            "objects": 1,
            "payloads": 1,
            "source_rates": [1],
            "source_max_gap_ms": [1000],
            "pipeline_fps": 1,
            "pipeline_latency_p50_us": None,
            "pipeline_latency_p99_us": None,
            "measurement_started_us": start,
            "measurement_ended_us": end,
            "stopped_us": time.monotonic_ns() // 1000,
        }
    )
)
