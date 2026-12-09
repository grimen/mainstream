# SPDX-License-Identifier: Apache-2.0
"""Exercise the sampler with bounded allocation and a controlled retained heap."""

import json
import subprocess
import sys

from memory_gate import assess_profile

for mode, expected in (("bounded", "pass"), ("growing", "fail")):
    raw = subprocess.check_output([sys.argv[1], mode], text=True)
    observation = json.loads(
        next(
            s.removeprefix("MEMORY_JSON ") for s in raw.splitlines() if s.startswith("MEMORY_JSON ")
        )
    )
    result = assess_profile(observation)
    assert result["status"] == expected, (mode, result)
