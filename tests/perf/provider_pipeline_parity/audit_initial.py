#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Recompute initial diagnostic hashes, useful rates and exact CSV windows."""

import json
import subprocess
import sys
import tempfile
from pathlib import Path

from run_comparison import LEGACY

sys.path.insert(0, str(LEGACY))
from direct_metrics import provider_metrics  # noqa: E402
from environment import sha256  # noqa: E402
from run_e2e import validate_csv, validate_result  # noqa: E402


def main():
    out = Path(sys.argv[1])
    archive = out / "initial-evidence.tar.zst"
    assert sha256(archive) == "98fd8774bc0686e75be153bc3dfdf5164b9685e578b3ab0ecdeb6e0e72c94539"
    with tempfile.TemporaryDirectory() as name:
        root = Path(name)
        subprocess.run(["tar", "--zstd", "-xf", str(archive.resolve()), "-C", name], check=True)
        files = {
            str(p.relative_to(root)): sha256(p) for p in sorted(root.rglob("*")) if p.is_file()
        }
        (out / "FILES.json").write_text(json.dumps(files, indent=2) + "\n")
        checks = []
        expected = json.loads((root / "expected-native.json").read_text())
        for series in ("smoke-r1", "sync-profile-r1"):
            case = root / series
            data = json.loads((case / "comparison.json").read_text())
            identity = data["identity"]
            seconds = int(data["arguments"][data["arguments"].index("--seconds") + 1])
            assert all(expected[p] == h for p, h in identity["sources"].items())
            assert identity["controller"] == sha256(case / "controller-source/run_comparison.py")
            assert all(
                sha256(root / "evidence-binaries" / Path(p).name) == h
                for p, h in identity["binaries"].items()
            )
            assert all(
                sha256(root / "evidence-binaries/plugins" / p) == h
                for p, h in identity["plugins"].items()
            )
            assert identity["assets"]["libnvdsinfer_custom_impl_Yolo.so"] == sha256(
                root / "evidence-binaries/libnvinfer_yolo_reference.so"
            )
            for row in data["rows"]:
                path = case / row["evidence"]
                assert sha256(path) == row["evidence_sha256"]
                evidence = json.loads(path.read_text())
                log = path.with_suffix(".log")
                if row["kind"] == "provider":
                    parsed = provider_metrics(log.read_text(), row["batch"], seconds, True)
                    assert not parsed["failures"] and parsed["infer_fps"] == row["rate"]
                    assert sha256(log) == evidence["log_sha256"]
                else:
                    assert not validate_result(evidence["result"], 8, seconds, 0)
                    for item in evidence["files"].values():
                        assert sha256(case / item["path"]) == item["sha256"]
                    assert not validate_csv(path.with_suffix(".csv"), evidence["result"], 0)
                checks.append(
                    dict(
                        series=series,
                        kind=row["kind"],
                        rate=row["rate"],
                        hashes_and_raw_validation=True,
                    )
                )
        for observation in json.loads((root / "frontend-r1/diagnostics.json").read_text()):
            case = root / "frontend-r1" / observation["variant"]
            evidence = observation["evidence"]
            for item in evidence["files"].values():
                assert sha256(case / item["path"]) == item["sha256"]
            assert not validate_csv(
                case / "amd/n8_b8_tracker0/diagnostic.csv", evidence["result"], 0
            )
            checks.append(
                dict(
                    series="frontend-r1",
                    variant=observation["variant"],
                    rate=evidence["result"]["pipeline_fps"],
                    diagnostic_only=True,
                    recorded_failures=evidence["failures"],
                )
            )
        report = dict(
            archive=archive.name,
            sha256=sha256(archive),
            bytes=archive.stat().st_size,
            files=len(files),
            every_member_hashed=True,
            runtime_source_commit="6455fa25",
            checks=checks,
            limitations=[
                "Short diagnostics only; no sustained parity claim.",
                "Inputs and compiled MXR caches omitted; their digests are retained.",
                "Message ablations deliberately fail full-graph payload validation.",
            ],
        )
        (out / "AUDIT.json").write_text(json.dumps(report, indent=2) + "\n")
        print(json.dumps(report))


if __name__ == "__main__":
    main()
