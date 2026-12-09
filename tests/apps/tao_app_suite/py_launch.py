#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Launch an unmodified TAO app with fork, a propagated exit code, and an optional cwd.

Python 3.14's default start method is forkserver. That child re-imports the app
without this process's LD_PRELOAD mapping, so the acceptance probe never sees
the pipeline. Fork keeps the probe. The parent stays in the app directory so
the app's relative sys.path entry still finds common.utils. The child may
chdir to the fixture so the LPR parser opens dict.txt from the process cwd.
"""

from __future__ import annotations

import argparse
import os
import runpy
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


def resolve(path: str) -> str:
    candidate = Path(path)
    if candidate.is_absolute():
        return str(candidate)
    return str((ROOT / candidate).resolve())


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--app-dir")
    parser.add_argument("--chdir")
    parser.add_argument("--child-chdir")
    parser.add_argument("--show-mask", action="store_true")
    parser.add_argument("--exec", action="store_true")
    parser.add_argument("rest", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    rest = args.rest
    if rest and rest[0] == "--":
        rest = rest[1:]
    if not rest:
        raise SystemExit("py_launch: missing command")
    if args.show_mask:
        os.environ["SHOW_MASK"] = "1"
    if args.exec:
        binary = resolve(rest[0])
        if args.chdir:
            os.chdir(resolve(args.chdir))
        os.execv(binary, [binary, *rest[1:]])
    import multiprocessing

    multiprocessing.set_start_method("fork", force=True)
    child_chdir = resolve(args.child_chdir) if args.child_chdir else None

    class _CheckingProcess(multiprocessing.Process):
        def start(self):
            target = self._target

            def wrapped(*target_args, **target_kwargs):
                if child_chdir:
                    os.chdir(child_chdir)
                return target(*target_args, **target_kwargs)

            self._target = wrapped
            return super().start()

        def join(self, timeout=None):
            super().join(timeout)
            code = self.exitcode
            raise SystemExit(0 if code == 0 else (code if code and code > 0 else 1))

    multiprocessing.Process = _CheckingProcess
    script = resolve(rest[0])
    argv = [script]
    for item in rest[1:]:
        candidate = Path(item)
        if candidate.is_absolute() or (ROOT / item).exists():
            argv.append(resolve(item))
        else:
            argv.append(item)
    sys.argv = argv
    if args.app_dir:
        os.chdir(resolve(args.app_dir))
    runpy.run_path(script, run_name="__main__")


if __name__ == "__main__":
    main()
