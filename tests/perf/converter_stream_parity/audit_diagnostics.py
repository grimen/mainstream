#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Recompute archived converter rates, CSV windows, controls and raw digests."""

# ruff: noqa: E402
import json
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "provider_pipeline_parity"))
from run_comparison import LEGACY, gpu_evidence

sys.path.insert(0, str(LEGACY))
from environment import sha256
from run_e2e import validate_csv, validate_result


def main():
    output = Path(sys.argv[1]).resolve()
    archive = json.loads((output / "ARCHIVE.json").read_text())
    assert sha256(output / archive["archive"]) == archive["sha256"]
    expected = json.loads((output / "FILES.json").read_text())
    checks = []
    with tempfile.TemporaryDirectory() as name:
        root = Path(name)
        subprocess.run(
            ["tar", "--zstd", "-xf", str(output / archive["archive"]), "-C", name], check=True
        )
        actual = {str(p.relative_to(root)): sha256(p) for p in root.rglob("*") if p.is_file()}
        assert actual == expected
        digests = set(actual.values())
        for manifest_path in sorted(root.glob("*/wait-comparison.json")):
            data = json.loads(manifest_path.read_text())
            case = manifest_path.parent
            bindings = {}
            for kind in ("plugins", "binaries"):
                bindings[kind] = all(h in digests for h in data["identity"][kind].values())
            bindings["controller"] = data.get("controller_sha256") in digests
            for row in data["rows"]:
                path = case / row["evidence"]
                assert sha256(path) == row["evidence_sha256"]
                evidence = json.loads(path.read_text())
                for item in evidence["files"].values():
                    assert sha256(case / item["path"]) == item["sha256"]
                if row["valid"]:
                    assert all(bindings.values()), (case.name, bindings)
                    assert not validate_result(evidence["result"], 8, data["seconds"], 0)
                    assert not validate_csv(path.with_suffix(".csv"), evidence["result"], 0)
                    assert not gpu_evidence(path.with_suffix(".log").read_text())["failures"]
                    assert row["rate"] == evidence["result"]["pipeline_fps"]
                checks.append(
                    dict(
                        series=case.name,
                        mode=row["mode"],
                        run=row["run"],
                        valid=row["valid"],
                        rate=row["rate"],
                        bindings=bindings,
                    )
                )
        assert checks
    result = dict(
        archive_sha256=archive["sha256"],
        every_member_hashed=True,
        raw_rates_and_csv_windows=True,
        checks=checks,
        limitations=[
            "Short diagnostics only; no sustained parity claim.",
            "Large inputs and compiled caches represented by digests.",
            "Rejected observer/setup attempts remain labelled evidence.",
        ],
    )
    (output / "AUDIT.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result))


if __name__ == "__main__":
    main()
