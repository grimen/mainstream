#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Link gate: the preprocess plugin dlsyms the open custom names, the custom
library defines them, and nvinfer records consumption at the runtime boundary.
"""
import sys
from pathlib import Path


def main():
    pre = Path(sys.argv[1]).read_bytes()
    inf = Path(sys.argv[2]).read_bytes()
    custom = Path(sys.argv[3]).read_bytes()
    for name in (b"CustomTensorPreparation", b"CustomAsyncTransformation", b"initLib"):
        if name not in pre:
            raise SystemExit(f"libgstnvdspreprocess.so missing {name.decode()}")
        if name not in custom:
            raise SystemExit(f"custom preprocess library missing {name.decode()}")
    if b'"kind":"consumed"' not in inf:
        raise SystemExit("libgstnvinfer.so missing the consumption record")
    print("link-ok")


if __name__ == "__main__":
    main()
