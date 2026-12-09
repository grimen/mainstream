#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run the frozen native protocol, then archive and audit without a live SSH session."""

import json
import os
import subprocess
import sys
from datetime import UTC, datetime
from pathlib import Path

from audit_checks import resolve_commit


def main():
    if len(sys.argv) not in (3, 4):
        raise SystemExit("usage: execute_final.py ROOT GIT_CHECKOUT [RUNTIME_REVISION]")
    root, checkout = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    # Resolve once, before hours of measurement, so a later HEAD move cannot change the record.
    commit = resolve_commit(checkout, sys.argv[3] if len(sys.argv) == 4 else "HEAD")
    if commit is None:
        raise SystemExit("runtime revision is not a commit in " + str(checkout))
    source = root / "source"
    harness = source / "tests/perf/provider_pipeline_parity"
    output = root.with_name(root.name + "-evidence-final")
    commands = [
        [
            sys.executable,
            str(harness / "final_protocol.py"),
            "--root",
            str(root / "sustained-r1"),
            "--repo",
            str(source),
            "--app",
            str(source / "build/release/apps/mainstream-app/deepstream-app"),
            "--resource-observer",
            str(root / "bin/resource_observer.so"),
            "--seconds",
            "300",
            "--runs",
            "3",
        ],
        [
            sys.executable,
            str(harness / "archive_final.py"),
            str(root),
            str(output),
            "--checkout",
            str(checkout),
            "--runtime-commit",
            commit,
        ],
        [sys.executable, str(harness / "audit_final.py"), str(output), "--checkout", str(checkout)],
    ]
    status = root / "job-status.json"
    if status.exists() or (root / "sustained-r1/final-comparison.json").exists() or output.exists():
        raise SystemExit("fresh final observation and output required")
    # Explicit exits: these gates must also hold under ``python -O``.
    for kind in ("resource", "overlap", "finite", "loop"):
        if not json.loads((root / (kind + "-r1/followup.json")).read_text())["complete"]:
            raise SystemExit(f"{kind} follow-up is incomplete")
    if json.loads((root / "SOURCE-CHECK.json").read_text())["mismatches"]:
        raise SystemExit("measured source tree differs from the checked source")
    for name in ("e2e_bench", "provider_bench"):
        if subprocess.run(["pgrep", "-x", name], capture_output=True).returncode != 1:
            raise SystemExit(f"{name} is already running, or pgrep failed")
    record = dict(
        pid=os.getpid(),
        started_utc=datetime.now(UTC).isoformat(),
        commands=commands,
        stage="starting",
        complete=False,
    )

    def save():
        temporary = status.with_suffix(".tmp")
        temporary.write_text(json.dumps(record, indent=2) + "\n")
        temporary.replace(status)

    save()
    for stage, command in zip(("sustained", "archive", "audit"), commands, strict=True):
        record["stage"] = stage
        save()
        with (root / (stage + ".log")).open("w") as log:
            result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT)
        record["returncode"] = result.returncode
        if result.returncode:
            record.update(stage="failed_" + stage, finished_utc=datetime.now(UTC).isoformat())
            save()
            raise SystemExit(result.returncode)
    record.update(stage="complete", complete=True, finished_utc=datetime.now(UTC).isoformat())
    save()


if __name__ == "__main__":
    main()
