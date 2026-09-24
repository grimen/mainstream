#!/usr/bin/env python3
"""Check the upstream sample's frame metadata trace and callback audit."""

import re
import sys


VALUES = re.compile(r"user_meta_data \[(\d+)\] = (-?\d+)")
AUDIT = re.compile(
    r"METADATA_RELEASE_AUDIT attached=(\d+) released=(\d+) freed=(\d+) failures=(\d+)"
)


def check(log: str) -> None:
    if "End of stream" not in log:
        raise ValueError("app did not reach EOS")
    if "ERROR from element" in log:
        raise ValueError("GStreamer reported an error (upstream app returns zero for errors)")

    attached = []
    retrieved = []
    current = None
    for line in log.splitlines():
        if "Setting user metadata array of 16" in line:
            current = []
            attached.append(current)
        elif "Retrieving user_meta_data array of 16" in line:
            current = []
            retrieved.append(current)
        else:
            match = VALUES.search(line)
            if match and current is not None:
                index, value = map(int, match.groups())
                if index != len(current):
                    raise ValueError(f"out-of-order metadata value {index}")
                current.append(value)
                if len(current) == 16:
                    current = None

    if len(attached) < 2:
        raise ValueError(f"too few frames with attached metadata: {len(attached)}")
    if len(attached) != len(retrieved):
        raise ValueError(f"attached/retrieved frame counts differ: {len(attached)}/{len(retrieved)}")
    if any(len(values) != 16 for values in attached + retrieved):
        raise ValueError("a frame did not print all 16 metadata values")
    for frame, (source, sink) in enumerate(zip(attached, retrieved)):
        if source != sink:
            raise ValueError(f"frame {frame} metadata changed between probes")

    audits = AUDIT.findall(log)
    if len(audits) != 1:
        raise ValueError("missing or duplicate release callback audit")
    count, released, freed, failures = map(int, audits[0])
    if count != len(attached) or released < count or freed != released or failures:
        raise ValueError(
            f"bad release audit: attached={count} released={released} "
            f"freed={freed} failures={failures}"
        )
    print(f"PASS: {count} frames preserved 16-byte metadata; {released} release callbacks freed payloads")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: check_user_metadata.py LOG")
    try:
        with open(sys.argv[1], encoding="utf-8", errors="replace") as stream:
            check(stream.read())
    except (OSError, ValueError) as exc:
        sys.exit(f"FAIL: {exc}")
