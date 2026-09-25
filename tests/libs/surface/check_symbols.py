#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Header-derived surface symbol oracle; complements the Tier-1 goldens."""
import pathlib
import re
import subprocess
import sys

header = pathlib.Path(sys.argv[1]).read_text()
expected = set(re.findall(r"\bint\s+((?:NvBufSurface|Raw2NvBufSurface)\w*)\s*\(", header))
assert expected, "no public symbols parsed"
output = subprocess.check_output([sys.argv[3], "-g", sys.argv[2]], text=True)
actual = set(re.findall(r"\bT\s+_?((?:NvBufSurface|Raw2NvBufSurface)\w*)\s*$", output, re.M))
assert expected == actual, f"missing={expected-actual}, unexpected={actual-expected}"
print(f"surface header oracle: {len(expected)} public symbols match")
