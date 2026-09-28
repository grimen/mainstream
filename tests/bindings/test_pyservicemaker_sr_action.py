#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Cloud SR command routing derived from the unchanged Service Maker samples."""

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "src/bindings"))

from pyservicemaker import CommonFactory, signal  # noqa: E402
from pyservicemaker._smart_record import SmartRecordingAction  # noqa: E402


class Source:
    def __init__(self, name):
        self.name = name
        self.events = []

    def get_name(self):
        return self.name

    def emit(self, name, *args):
        self.events.append((name, args))


class Element:
    def __init__(self, source):
        self.gst = source


def main():
    assert isinstance(CommonFactory.create("smart_recording_action", "sr"), signal.Emitter)
    controller = SmartRecordingAction(consume=False)
    controller.set({"msgconv-config-file": str(ROOT / "src/apps/sample_apps/"
                     "deepstream-test5/configs/dstest5_msgconv_sample_config.txt")})
    sources = [Source("src_0"), Source("src_1")]
    for source in sources:
        controller.attach("start-sr", Element(source))
        controller.attach("stop-sr", Element(source))
    controller.dispatch({"command": "start-recording", "duration": 2,
                         "sensor": {"id": "HWY_20_AND_LOCUST__EBA__4_11_2018_4_59_59_508_AM_UTC-07_00"}})
    assert sources[0].events == [("start-sr", (None, 1, 2, None))]
    assert not sources[1].events
    controller.dispatch({"command": "stop-recording",
                         "sensor": {"id": "HWY_20_AND_LOCUST__WBA__4_11_2018_4_59_59_379_AM_UTC-07_00"}})
    assert sources[1].events == [("stop-sr", (0,))]
    try:
        controller.dispatch({"command": "start-recording", "duration": 2,
                             "sensor": {"id": "unknown"}})
    except ValueError:
        pass
    else:
        raise AssertionError("unknown sensor triggered a recording")
    print("smart-record cloud commands route by sensor ID to mode-1 source actions")


if __name__ == "__main__":
    main()
