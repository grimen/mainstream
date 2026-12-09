# SPDX-License-Identifier: Apache-2.0
"""SDK consumers resolve these public APIs by their documented library names."""

import ctypes
import sys
from pathlib import Path

root = Path(sys.argv[1])
for library, symbols in (
    ("libnvdsbufferpool.so", ("gst_nvds_buffer_pool_new", "gst_nvds_buffer_pool_get_type")),
    (
        "libgstnvcustomhelper.so",
        ("gst_nvevent_dec_skip_frame_update", "gst_nvevent_parse_dec_skip_frame_update"),
    ),
):
    handle = ctypes.CDLL(str(root / library))
    for symbol in symbols:
        assert getattr(handle, symbol)
