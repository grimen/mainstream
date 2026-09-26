#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""SourceConfig contract from the unmodified Service Maker test5 source lists."""

from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "src" / "bindings"))


def main() -> int:
    try:
        import yaml  # noqa: F401 — SourceConfig.load uses PyYAML too.
    except ImportError:
        print("SKIP PyYAML is required by the upstream Service Maker YAML samples")
        return 0

    from pyservicemaker import SourceConfig, osd, utils

    # test5's auxiliary monitors must be constructible without native C++.
    event_handler = osd.EventHandler(osd=None, tiler=None, renderer=None)
    assert not event_handler.started
    event_handler.start()
    assert event_handler.started
    engine_monitor = utils.EngineFileMonitor(None, None)
    assert not engine_monitor.started
    engine_monitor.start()
    assert engine_monitor.started

    samples = ROOT / "src/service-maker/sources/apps/python/pipeline_api/deepstream_test5_app"
    static = SourceConfig().load(samples / "source_list_static.yaml")
    assert static.source_type == "nvurisrcbin"
    assert static.source_properties["file-loop"] is True
    assert len(static.sensor_list) == 2
    assert static.sensor_list[0].sensor_id == "UniqueSensorId1"
    assert static.sensor_list[0].sensor_name == "UniqueSensorName1"
    assert static.sensor_list[0].uri.endswith("sample_1080p_h264.mp4")

    dynamic = SourceConfig().load(samples / "source_list_dynamic.yaml")
    assert dynamic.source_type == "nvmultiurisrcbin"
    assert len(dynamic.sensor_list) >= 1
    assert all(sensor.uri and sensor.sensor_id for sensor in dynamic.sensor_list)
    print("pyservicemaker sample SourceConfig contract passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
