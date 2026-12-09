#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Write or check SUMMARY.json and RESOURCE_SUMMARY.json from the archived raw evidence.

Every number is copied or recomputed from archive members; the only authored
text is the per-cell resource interpretation below.
"""

import argparse
import hashlib
import json
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

from audit_checks import AuditError, require

MANIFEST = "sustained-r1/final-comparison.json"
COPIED = (
    "protocol",
    "started_utc",
    "finished_utc",
    "complete",
    "sustained",
    "summary",
    "latency",
    "performance_controls",
    "launch_environment",
)
MODEL = "yolov8s.onnx"
BIN_SECONDS = 100
# Retained handle and heap scopes. Copy-byte and pool-call counters are cumulative
# activity rather than retained resources and stay in the raw evidence only.
RETAINED_SCOPES = ("hip_", "va_", "glibc_heap.")
# Authored reading of the numbers in this file; it is not computed. A change to
# the evidence needs a deliberate new reading here, or the check fails on the cell.
INTERPRETATION = {
    "n8_b8_tracker0": (
        "Visible handles and private pinned storage stay constant; process RSS rises "
        "slowly within the observed window."
    ),
    "n16_b16_tracker0": (
        "Balanced teardown and constant private pinned/stream/import scopes. Total N16 "
        "device allocations and RSS still grow late; a streaming bound is unproven."
    ),
}


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def render(value):
    return json.dumps(value, indent=2) + "\n"


def throughput_summary(manifest, manifest_sha256, archive_sha256):
    models = {row["model_sha256"] for row in manifest["rows"]}
    require(models == {manifest["identity"]["assets"][MODEL]}, "rows do not share the frozen model")
    return {
        **{key: manifest[key] for key in COPIED},
        "model_sha256": models.pop(),
        "source_manifest_sha256": manifest_sha256,
        "archive_sha256": archive_sha256,
    }


def rss_bins(samples, started_us, seconds):
    """Median RSS per 100-second bin of the measurement window, half-open on the right."""
    require(seconds % BIN_SECONDS == 0, "measurement is not a whole number of bins")
    bins = []
    for start in range(0, seconds, BIN_SECONDS):
        low = started_us + start * 1_000_000
        high = low + BIN_SECONDS * 1_000_000
        values = [row["rss_kib"] for row in samples if low <= row["monotonic_us"] < high]
        require(values, "no resource sample in bin starting at", start)
        bins.append(
            dict(
                start_seconds=start,
                end_seconds=start + BIN_SECONDS,
                rss_mib_median=statistics.median(values) / 1024,
                samples=len(values),
            )
        )
    return bins


def resource_cell(row, evidence, samples, api_samples):
    """Summary of one resource observation; file digests are added by the caller."""
    result = evidence["result"]
    seconds = row["seconds"]
    require(
        result["measurement_ended_us"] - result["measurement_started_us"] == seconds * 1_000_000,
        "resource window differs from the planned duration",
    )
    final = [sample for sample in api_samples if sample.get("final")]
    require(len(final) == 1 and api_samples[-1] is final[0], "expected one final counter sample")
    require(row["cell"] in INTERPRETATION, "no authored interpretation for", row["cell"])
    return dict(
        measurement_seconds=seconds,
        resource_summary=evidence["resource_summary"],
        bins=rss_bins(samples, result["measurement_started_us"], seconds),
        api_metrics={
            name: value
            for name, value in evidence["api_counters"]["metrics"].items()
            if name.startswith(RETAINED_SCOPES)
        },
        final_api_counts=final[0]["counts"],
        interpretation=INTERPRETATION[row["cell"]],
    )


def resource_rows(manifest):
    rows = [row for row in manifest["rows"] if row["kind"] == "resource"]
    require(rows and len({row["cell"] for row in rows}) == len(rows), "one resource row per cell")
    return rows


def members(manifest):
    """Archive members, beyond the manifest, that the two derived files are computed from."""
    case = Path(MANIFEST).parent
    return [str(case / row["evidence"]) for row in resource_rows(manifest)]


def jsonl(path):
    return [json.loads(line) for line in path.read_text().splitlines()]


def derive(root, archive_sha256):
    """Both derived documents, keyed by file name, from an unpacked archive root."""
    root = Path(root)
    manifest = json.loads((root / MANIFEST).read_text())
    case = (root / MANIFEST).parent
    resources = {}
    for row in resource_rows(manifest):
        path = case / row["evidence"]
        require(
            sha256(path) == row["evidence_sha256"], "evidence digest mismatch:", row["evidence"]
        )
        evidence = json.loads(path.read_text())
        raw, api = case / evidence["files"]["resources"]["path"], evidence["api_counters_file"]
        require(sha256(raw) == evidence["files"]["resources"]["sha256"], "resource journal changed")
        require(sha256(case / api["path"]) == api["sha256"], "API counter journal changed")
        resources[row["cell"]] = dict(
            source_evidence_sha256=row["evidence_sha256"],
            source_resources_sha256=evidence["files"]["resources"]["sha256"],
            source_api_sha256=api["sha256"],
            **resource_cell(row, evidence, jsonl(raw), jsonl(case / api["path"])),
        )
    return {
        "SUMMARY.json": throughput_summary(manifest, sha256(root / MANIFEST), archive_sha256),
        "RESOURCE_SUMMARY.json": resources,
    }


def differences(output, derived):
    """Names of derived files under ``output`` that differ from what the evidence produces."""
    return [
        name
        for name, value in derived.items()
        if not (output / name).is_file() or (output / name).read_text() != render(value)
    ]


def extract(archive, target, names):
    subprocess.run(
        ["tar", "--zstd", "-xf", str(archive), "-C", str(target), *("./" + n for n in names)],
        check=True,
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="directory holding ARCHIVE.json and the archive")
    parser.add_argument(
        "--root", type=Path, help="already unpacked archive; default: unpack members"
    )
    parser.add_argument("--check", action="store_true", help="compare instead of writing")
    args = parser.parse_args()
    output = args.output.resolve()
    record = json.loads((output / "ARCHIVE.json").read_text())
    try:
        require(sha256(output / record["archive"]) == record["sha256"], "archive digest mismatch")
        with tempfile.TemporaryDirectory() as name:
            root = args.root.resolve() if args.root else Path(name)
            if not args.root:
                # Two passes: the manifest names the few further members needed.
                extract(output / record["archive"], root, [MANIFEST])
                manifest = json.loads((root / MANIFEST).read_text())
                needed = members(manifest)
                extract(output / record["archive"], root, needed)
                journals = []
                for member in needed:
                    evidence = json.loads((root / member).read_text())
                    journals += [
                        str(Path(MANIFEST).parent / evidence["files"]["resources"]["path"]),
                        str(Path(MANIFEST).parent / evidence["api_counters_file"]["path"]),
                    ]
                extract(output / record["archive"], root, journals)
            derived = derive(root, record["sha256"])
        if args.check:
            changed = differences(output, derived)
            require(not changed, "committed files differ from the archived evidence:", changed)
        else:
            for name, value in derived.items():
                (output / name).write_text(render(value))
    except AuditError as error:
        raise SystemExit(f"summarize_final: {error}") from error
    print(json.dumps({name: "matches" if args.check else "written" for name in derived}))


if __name__ == "__main__":
    sys.exit(main())
