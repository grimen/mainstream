#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
import argparse
import json
from datetime import UTC, datetime
from pathlib import Path


def snapshot(pid, proc_root=Path("/proc")):
    result = {"pid": pid, "timestamp_utc": datetime.now(UTC).isoformat(), "alive": False}
    process = Path(proc_root) / str(pid)
    try:
        status = dict(
            line.split(":", 1)
            for line in (process / "status").read_text().splitlines()
            if ":" in line
        )
        result["fds"] = len(list((process / "fd").iterdir()))
    except (OSError, ProcessLookupError):
        return result
    result["alive"] = True
    for source, target in (
        ("VmRSS", "rss_kib"),
        ("VmSize", "vsz_kib"),
        ("VmPin", "pinned_kib"),
        ("VmLck", "locked_kib"),
    ):
        fields = status.get(source, "").split()
        result[target] = int(fields[0]) if len(fields) == 2 and fields[1] == "kB" else None
    result["threads"] = int(status["Threads"]) if "Threads" in status else None
    clients = {}
    for info in (process / "fdinfo").glob("*"):
        try:
            fields = {
                key: value.strip()
                for line in info.read_text().splitlines()
                if line.startswith("drm-") and ":" in line
                for key, value in [line.split(":", 1)]
            }
        except OSError:
            continue
        if not fields:
            continue
        # Duplicated file descriptors may describe the same DRM client.
        identity = (
            fields.get("drm-driver"),
            fields.get("drm-pdev"),
            fields.get("drm-client-id", info.name),
        )
        clients[identity] = fields
    result["drm_clients"] = list(clients.values())
    return result


def main():
    parser = argparse.ArgumentParser(description="Capture one process resource sample as JSON")
    parser.add_argument("pid", type=int)
    args = parser.parse_args()
    print(json.dumps(snapshot(args.pid), sort_keys=True))


if __name__ == "__main__":
    main()
