#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""A6 harness gate — from GOLDENS-NORMALIZATION.md + TEST-ABI-SPEC §5, not from diff.py.

Self-diff clean; ref vs amd (1e-6 confidence drift) PASS; objectId/objType/bbox
perturbation FAIL; timestampNs-only mismatch PASS (strip); ntpTimestamp-only
mismatch FAIL; non-allowlisted float FAIL; CLI flags; parity.md verdict required.
"""
from __future__ import annotations

import importlib.util
import json
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
DIFF_PY = REPO / "tools" / "goldens" / "diff.py"
FIXTURES = Path(__file__).resolve().parent / "fixtures"
REF = FIXTURES / "ref"
AMD = FIXTURES / "amd"

fails = 0


def check(cond: bool, msg: str) -> None:
    global fails
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        fails += 1


def load_diff_mod():
    spec = importlib.util.spec_from_file_location("goldens_diff", DIFF_PY)
    mod = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(mod)
    return mod


def run_cli(ref: Path, amd: Path, *extra: str, report: Path | None = None):
    if report is None:
        tmp = Path(tempfile.mkdtemp(prefix="a6-report-"))
        report = tmp / "parity.md"
    cmd = [
        sys.executable,
        str(DIFF_PY),
        str(ref),
        str(amd),
        "--mode",
        "strict",
        "--float-tol",
        "1e-4",
        "--report",
        str(report),
        *extra,
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    return proc.returncode, report, proc.stdout, proc.stderr


def write_jsonl(dir_: Path, records: list[dict], name: str = "stream.jsonl") -> None:
    dir_.mkdir(parents=True, exist_ok=True)
    path = dir_ / name
    with path.open("w", encoding="utf-8") as f:
        for rec in records:
            f.write(json.dumps(rec) + "\n")


def base_rec(**overrides) -> dict:
    rec = {
        "version": "1.0",
        "placeId": "plc1",
        "sensorId": 0,
        "frameId": 0,
        "timestampNs": 1700000000000000000,
        "signature": "deadbeef",
        "objects": [
            {
                "objectId": 100,
                "objType": "vehicle",
                "confidence": 0.9123456789,
                "bbox": [100.0, 200.0, 50.0, 60.0],
            }
        ],
    }
    rec.update(overrides)
    return rec


def test_cli_corpus() -> None:
    code, report, out, err = run_cli(REF, REF)
    check(code == 0, f"self-diff ref exit 0 (got {code} {err})")
    check(report.is_file(), "self-diff writes --report")
    check("VERDICT: PASS" in (out + report.read_text()), "self-diff VERDICT PASS")

    code, report, out, _ = run_cli(AMD, AMD)
    check(code == 0, f"self-diff amd exit 0 (got {code})")

    code, report, out, _ = run_cli(REF, AMD)
    check(code == 0, f"ref vs amd (1e-6 drift) PASS (got {code})")
    check("VERDICT: PASS" in (out + report.read_text()), "ref/amd VERDICT PASS")


def test_perturbation() -> None:
    tmp = Path(tempfile.mkdtemp(prefix="a6-pert-"))
    cases = [
        ("objectId", lambda r: _set_obj(r, "objectId", 999)),
        ("objType", lambda r: _set_obj(r, "objType", "person")),
        ("bbox", lambda r: _set_obj(r, "bbox", [900.0, 200.0, 50.0, 60.0])),
    ]
    src = json.loads((REF / "stream.jsonl").read_text().splitlines()[0])
    for label, mut in cases:
        left = tmp / f"{label}-a"
        right = tmp / f"{label}-b"
        write_jsonl(left, [src])
        write_jsonl(right, [mut(json.loads(json.dumps(src)))])
        code, report, out, _ = run_cli(left, right)
        check(code == 1, f"perturb {label} exit 1 (got {code})")
        text = report.read_text() if report.is_file() else ""
        check("VERDICT: FAIL" in (out + text), f"perturb {label} VERDICT FAIL")
        check(label in text or label in out, f"perturb {label} names the field")


def _set_obj(rec: dict, key: str, val) -> dict:
    rec = json.loads(json.dumps(rec))
    rec["objects"][0][key] = val
    return rec


def test_strip_timestamp() -> None:
    tmp = Path(tempfile.mkdtemp(prefix="a6-strip-"))
    a, b = tmp / "a", tmp / "b"
    rec = base_rec()
    rec2 = base_rec(timestampNs=999, signature="other")
    write_jsonl(a, [rec])
    write_jsonl(b, [rec2])
    code, report, out, _ = run_cli(a, b)
    check(code == 0, f"timestampNs+signature strip PASS (got {code})")
    check("VERDICT: PASS" in (out + report.read_text()), "strip VERDICT PASS")


def test_ntp_timestamp_mismatch() -> None:
    """An unlisted timestamp field must remain exact in strict mode."""
    tmp = Path(tempfile.mkdtemp(prefix="a6-ntp-"))
    a, b = tmp / "a", tmp / "b"
    write_jsonl(a, [base_rec(ntpTimestamp=1700000000000000000)])
    write_jsonl(b, [base_rec(ntpTimestamp=1700000000000000001)])
    code, report, out, _ = run_cli(a, b)
    check(code == 1, f"ntpTimestamp-only mismatch fails strict diff (got {code})")
    text = report.read_text() if report.is_file() else ""
    check("VERDICT: FAIL" in (out + text), "ntpTimestamp mismatch reports FAIL")
    check("ntpTimestamp" in text, "ntpTimestamp mismatch names the field")


def test_allowlist_unit() -> None:
    mod = load_diff_mod()
    # allowlisted confidence: 1e-6 relative PASS
    a = {"confidence": 0.9123456789}
    b = {"confidence": 0.9123466789}
    ok, _ = mod.tolerant_equal(a, b, path="")
    check(ok, "confidence 1e-6 drift allowlisted")

    # bbox vector member uses parent field name
    ok, _ = mod.tolerant_equal({"bbox": [100.00004999, 200.0, 50.0, 60.0]},
                               {"bbox": [100.00014999, 200.0, 50.0, 60.0]},
                               path="")
    check(ok, "bbox member 1e-6 drift allowlisted")

    ok, path = mod.tolerant_equal({"bbox": [100.0, 200.0, 50.0, 60.0]},
                                  {"bbox": [900.0, 200.0, 50.0, 60.0]},
                                  path="")
    check(not ok, "bbox jump FAIL")
    check("bbox" in path, f"bbox mismatch path ({path})")

    # non-allowlisted float must be bit-exact
    ok, path = mod.tolerant_equal({"trackerConfidence": 0.5},
                                  {"trackerConfidence": 0.5 + 1e-5},
                                  path="")
    check(not ok, "trackerConfidence drift FAIL")
    check("trackerConfidence" in path, "names trackerConfidence")

    # frameId exact — int vs float is a mismatch
    ok, path = mod.tolerant_equal({"frameId": 0}, {"frameId": 0.0}, path="")
    check(not ok, "frameId 0 vs 0.0 FAIL")
    check("frameId" in path, "names frameId")

    ok, _ = mod.tolerant_equal({"objectId": 100}, {"objectId": 100}, path="")
    check(ok, "objectId exact match")
    ok, _ = mod.tolerant_equal({"objectId": 100}, {"objectId": 101}, path="")
    check(not ok, "objectId exact mismatch")


def test_cli_flags() -> None:
    tmp = Path(tempfile.mkdtemp(prefix="a6-cli-"))
    report = tmp / "custom-parity.md"
    code, _, out, err = run_cli(REF, AMD, report=report)
    check(code == 0, "CLI with --mode/--float-tol/--report")
    check(report.is_file() and "VERDICT: PASS" in report.read_text(), "custom report path")

    proc = subprocess.run(
        [sys.executable, str(DIFF_PY), str(REF), str(AMD), "--mode", "statistical",
         "--report", str(tmp / "stat.md")],
        capture_output=True,
        text=True,
    )
    check(proc.returncode == 2, f"statistical deferred exit 2 (got {proc.returncode})")
    check("deferred" in (proc.stdout + proc.stderr).lower() or "#7" in (proc.stdout + proc.stderr),
          "statistical mentions deferral")

    proc = subprocess.run([sys.executable, str(DIFF_PY)], capture_output=True, text=True)
    check(proc.returncode == 2, "usage exit 2")


def main() -> int:
    if not DIFF_PY.is_file():
        print(f"missing {DIFF_PY}", file=sys.stderr)
        return 1
    test_allowlist_unit()
    test_cli_corpus()
    test_perturbation()
    test_strip_timestamp()
    test_ntp_timestamp_mismatch()
    test_cli_flags()
    if fails:
        print(f"\n{fails} FAILURES", file=sys.stderr)
        return 1
    print("all goldens harness tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
