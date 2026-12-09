# SPDX-License-Identifier: Apache-2.0
import hashlib
import json
import tempfile
import unittest
from pathlib import Path

from audit_checks import AuditError
from summarize_final import derive, differences, render, rss_bins

CELL = "n8_b8_tracker0"
START = 5_000_000


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    return hashlib.sha256(text.encode()).hexdigest()


def evidence_root(root, seconds=200):
    """A minimal unpacked archive: one resource observation of ``seconds`` at 1 Hz."""
    case = root / "sustained-r1"
    # One sample before the window, then RSS 100 MiB in the first bin and 300 MiB later.
    samples = [dict(monotonic_us=START - 1, rss_kib=7)] + [
        dict(monotonic_us=START + second * 1_000_000, rss_kib=(102400 if second < 100 else 307200))
        for second in range(seconds)
    ]
    counts = dict(hip_device=dict(created=9, released=9, live=0, units=0))
    api = [dict(final=False, counts={}), dict(final=True, counts=counts)]
    journal = write(
        case / f"amd/{CELL}/resource-1.resources.jsonl",
        "".join(json.dumps(row) + "\n" for row in samples),
    )
    counters = write(
        case / f"amd/{CELL}/resource-1.api.7.jsonl", "".join(json.dumps(row) + "\n" for row in api)
    )
    evidence = dict(
        result=dict(measurement_started_us=START, measurement_ended_us=START + seconds * 1_000_000),
        resource_summary=dict(samples=seconds),
        files=dict(resources=dict(path=f"amd/{CELL}/resource-1.resources.jsonl", sha256=journal)),
        api_counters_file=dict(path=f"amd/{CELL}/resource-1.api.7.jsonl", sha256=counters),
        api_counters=dict(
            metrics={
                "copies.d2d_bytes": dict(max=1),
                "hip_device.live": dict(min=3, max=5),
                "gst_pool.calls": dict(max=2),
                "va_surfaces.live": dict(min=8, max=8),
                "glibc_heap.in_use_bytes": dict(min=1, max=2),
            }
        ),
    )
    digest = write(case / f"amd/{CELL}/resource-1.json", json.dumps(evidence))
    manifest = dict(
        protocol="p",
        started_utc="a",
        finished_utc="b",
        complete=True,
        sustained=True,
        summary=[dict(cell=CELL, gpu_fps=1000.0)],
        latency={CELL: []},
        performance_controls=dict(X="1"),
        launch_environment=dict(PATH="/usr/bin"),
        identity=dict(assets={"yolov8s.onnx": "model"}, plugins=dict(secret="not copied")),
        rows=[
            dict(kind="gpu", cell=CELL, model_sha256="model"),
            dict(
                kind="resource",
                cell=CELL,
                seconds=seconds,
                model_sha256="model",
                evidence=f"amd/{CELL}/resource-1.json",
                evidence_sha256=digest,
            ),
        ],
    )
    return write(case / "final-comparison.json", json.dumps(manifest)), digest, journal, counters


class SummarizeFinalTests(unittest.TestCase):
    def test_summaries_bind_copied_tables_to_manifest_archive_and_raw_digests(self):
        with tempfile.TemporaryDirectory() as name:
            manifest, evidence, journal, counters = evidence_root(Path(name))
            derived = derive(Path(name), "archive")
        summary = derived["SUMMARY.json"]
        self.assertEqual(summary["source_manifest_sha256"], manifest)
        self.assertEqual(summary["archive_sha256"], "archive")
        self.assertEqual(summary["model_sha256"], "model")
        self.assertEqual(summary["summary"], [dict(cell=CELL, gpu_fps=1000.0)])
        self.assertNotIn("identity", summary)
        self.assertNotIn("rows", summary)
        cell = derived["RESOURCE_SUMMARY.json"][CELL]
        self.assertEqual(
            (cell["source_evidence_sha256"], cell["source_resources_sha256"]), (evidence, journal)
        )
        self.assertEqual(cell["source_api_sha256"], counters)
        self.assertEqual(cell["measurement_seconds"], 200)
        self.assertEqual(
            cell["bins"],
            [
                dict(start_seconds=0, end_seconds=100, rss_mib_median=100.0, samples=100),
                dict(start_seconds=100, end_seconds=200, rss_mib_median=300.0, samples=100),
            ],
        )
        self.assertEqual(
            list(cell["api_metrics"]),
            ["hip_device.live", "va_surfaces.live", "glibc_heap.in_use_bytes"],
        )
        self.assertEqual(cell["final_api_counts"]["hip_device"]["created"], 9)
        self.assertTrue(cell["interpretation"])

    def test_bins_exclude_samples_outside_the_measurement_window(self):
        rows = [
            dict(monotonic_us=us, rss_kib=kib)
            for us, kib in ((99, 9), (100, 1024), (100_000_100, 9))
        ]
        self.assertEqual(
            rss_bins(rows, 100, 100),
            [dict(start_seconds=0, end_seconds=100, rss_mib_median=1.0, samples=1)],
        )
        with self.assertRaises(AuditError):
            rss_bins(rows[:1], 100, 100)
        with self.assertRaises(AuditError):
            rss_bins(rows, 100, 150)

    def test_changed_raw_evidence_or_mixed_model_is_rejected(self):
        for mutation in ("journal", "counters", "evidence", "model", "window"):
            with tempfile.TemporaryDirectory() as name:
                root = Path(name)
                evidence_root(root)
                case = root / "sustained-r1"
                if mutation == "journal":
                    path = case / f"amd/{CELL}/resource-1.resources.jsonl"
                    path.write_text(path.read_text().replace("307200", "102400"))
                elif mutation == "counters":
                    (case / f"amd/{CELL}/resource-1.api.7.jsonl").write_text("{}\n")
                elif mutation == "evidence":
                    path = case / f"amd/{CELL}/resource-1.json"
                    path.write_text(path.read_text() + " ")
                else:
                    path = case / "final-comparison.json"
                    manifest = json.loads(path.read_text())
                    if mutation == "model":
                        manifest["rows"][0]["model_sha256"] = "other"
                    else:
                        manifest["rows"][1]["seconds"] = 300
                    path.write_text(json.dumps(manifest))
                with self.assertRaises(AuditError, msg=mutation):
                    derive(root, "archive")

    def test_check_reports_missing_and_edited_committed_files(self):
        with tempfile.TemporaryDirectory() as name:
            root, output = Path(name) / "root", Path(name) / "output"
            output.mkdir()
            evidence_root(root)
            derived = derive(root, "archive")
            self.assertEqual(
                differences(output, derived), ["SUMMARY.json", "RESOURCE_SUMMARY.json"]
            )
            for file, value in derived.items():
                (output / file).write_text(render(value))
            self.assertEqual(differences(output, derived), [])
            edited = json.loads((output / "SUMMARY.json").read_text())
            edited["summary"][0]["gpu_fps"] = 1100.0
            (output / "SUMMARY.json").write_text(render(edited))
            self.assertEqual(differences(output, derived), ["SUMMARY.json"])


if __name__ == "__main__":
    unittest.main()
