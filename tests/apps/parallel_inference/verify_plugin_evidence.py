#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 mainstream contributors
# SPDX-License-Identifier: Apache-2.0

"""Attest gst-inspect plugin binaries and bind tap observations to them."""

from __future__ import annotations

import hashlib
import os
import pathlib
import re
import sys
from typing import NoReturn

# NVIDIA sample builds use libnvdsgst_*.so. This tree's gst-plugins are
# gstnvds*.so / gstnvinfer.so. Either basename is the real factory library.
EXPECTED_LIBRARY_PREFIX = {
    "nvdsmetamux": ("libnvdsgst_metamux.so", "gstnvdsmetamux.so"),
    "nvdsosd": ("libnvdsgst_osd.so", "gstnvdsosd.so"),
    "nvinfer": ("libnvdsgst_infer.so", "gstnvinfer.so"),
    "nvinferserver": ("libnvdsgst_inferserver.so", "gstnvinferserver.so"),
}


def fail(message: str) -> NoReturn:
    raise SystemExit(f"plugin evidence rejected: {message}")


def sha256(path: pathlib.Path) -> str:
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def one(pattern: str, text: str, label: str) -> str:
    matches = re.findall(pattern, text, flags=re.MULTILINE)
    if len(matches) != 1:
        fail(f"expected one {label}, observed {len(matches)}")
    return matches[0].strip()


def attest(report_dir: pathlib.Path, factories: list[str]) -> int:
    if not factories:
        fail("no required factories were provided")
    seen_names: set[str] = set()
    for factory in factories:
        if factory not in EXPECTED_LIBRARY_PREFIX:
            fail(f"unsupported required factory: {factory}")
        report = report_dir / f"{factory}.txt"
        if not report.is_file() or not os.access(report, os.R_OK):
            fail(f"missing or unreadable gst-inspect report: {report}")
        text = report.read_text(encoding="utf-8")
        plugin_name = one(r"^\s+Name\s+([^\s].*)$", text, f"Plugin Details Name in {report}")
        raw_filename = one(
            r"^\s+Filename\s+([^\s].*)$", text, f"Plugin Details Filename in {report}"
        )
        filename = pathlib.Path(raw_filename)
        if not filename.is_absolute():
            fail(f"plugin Filename is not absolute for {factory}: {raw_filename}")
        try:
            resolved = filename.resolve(strict=True)
        except FileNotFoundError:
            fail(f"plugin binary is missing for {factory}: {raw_filename}")
        if (
            not resolved.is_file()
            or resolved.stat().st_mode & 0o444 == 0
            or not os.access(resolved, os.R_OK)
        ):
            fail(f"plugin binary is not a readable regular file for {factory}: {resolved}")
        expected_prefixes = EXPECTED_LIBRARY_PREFIX[factory]
        if not any(resolved.name.startswith(prefix) for prefix in expected_prefixes):
            fail(
                f"plugin binary path does not match {factory}: {resolved} "
                f"(expected basename prefix {' or '.join(expected_prefixes)})"
            )
        if plugin_name in seen_names:
            fail(f"duplicate attested plugin name: {plugin_name}")
        seen_names.add(plugin_name)
        print(f"PLUGIN_BINARY\t{factory}\t{plugin_name}\t{resolved}\t{sha256(resolved)}")
    return 0


def check_trace(attestation: pathlib.Path, trace: pathlib.Path) -> int:
    attested: set[tuple[str, str]] = set()
    with attestation.open(encoding="utf-8") as stream:
        for line in stream:
            fields = line.rstrip("\n").split("\t")
            if len(fields) != 5 or fields[0] != "PLUGIN_BINARY":
                fail(f"malformed plugin attestation row: {line.rstrip()}")
            _, factory, plugin_name, raw_path, expected_hash = fields
            path = pathlib.Path(raw_path)
            if (
                not path.is_file()
                or path.stat().st_mode & 0o444 == 0
                or not os.access(path, os.R_OK)
            ):
                fail(f"attested plugin binary became missing or unreadable: {path}")
            if sha256(path) != expected_hash:
                fail(f"attested plugin binary hash changed: {path}")
            attested.add((factory, plugin_name))

    observed: set[tuple[str, str]] = set()
    with trace.open(encoding="utf-8") as stream:
        for line in stream:
            fields = line.rstrip("\n").split("\t")
            if len(fields) != 3 or fields[:2] != ["RUNTIME", "PLUGIN"]:
                continue
            match = re.fullmatch(r"([^;]+);plugin=([^;]+)", fields[2])
            if match is None:
                fail(f"malformed tap plugin identity: {fields[2]}")
            observed.add((match.group(1), match.group(2)))
    if not observed:
        fail("native OSD trace recorded no plugin identity")
    unattested = observed - attested
    if unattested:
        fail(f"native OSD trace observed unattested plugin identities: {sorted(unattested)}")
    print(f"PASS: {len(observed)} tap-observed plugin identities match binary attestations")
    return 0


def main() -> int:
    if len(sys.argv) >= 4 and sys.argv[1] == "attest":
        return attest(pathlib.Path(sys.argv[2]), sys.argv[3:])
    if len(sys.argv) == 4 and sys.argv[1] == "check-trace":
        return check_trace(pathlib.Path(sys.argv[2]), pathlib.Path(sys.argv[3]))
    print(
        "usage: verify_plugin_evidence.py attest REPORT_DIR FACTORY...\n"
        "       verify_plugin_evidence.py check-trace ATTESTATION TRACE",
        file=sys.stderr,
    )
    return 2


if __name__ == "__main__":
    sys.exit(main())
