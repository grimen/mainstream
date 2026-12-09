# SPDX-License-Identifier: Apache-2.0
import copy
import json
import tempfile
import unittest
from pathlib import Path

from environment import sha256
from resource_audit import audit_counter_samples, audit_drm_samples, audit_entry, audit_series

WINDOW = {"measurement_started_us": 1_000_000, "measurement_ended_us": 5_000_000}


def samples(kind):
    rows = []
    for i in range(6):
        final = i == 5
        count = {"created": 2, "released": 2 if final else 0, "live": 0 if final else 2}
        row = {"monotonic_us": (i + 1) * 1_000_000, "final": final}
        if kind == "api":
            row.update(
                pid=77,
                surface_observation=False,
                gst_pool_observation=True,
                overflows=0,
                untracked_releases=0,
                binding_overflows=0,
                resolution_failures=0,
                counts={
                    "hip_device": count | {"units": 0 if final else 128},
                    "surfaces": {"created": 0, "released": 0, "live": 0, "units": 0},
                },
                copies={
                    "sync_calls": i + 1,
                    "async_calls": i + 1,
                    "h2h_bytes": 0,
                    "h2d_bytes": 0,
                    "d2h_bytes": (i + 1) * 16,
                    "d2d_bytes": 0,
                    "default_bytes": 0,
                    "unknown_bytes": 0,
                },
                gst_pool={
                    "calls": i + 1,
                    "success": i + 1,
                    "empty_misses": 0,
                    "dontwait": i + 1,
                    "flushing": 0,
                    "other": 0,
                    "elapsed_ns": (i + 1) * 10,
                    "max_elapsed_ns": 10,
                },
                glibc_heap={
                    "arena_bytes": 2048,
                    "in_use_bytes": 512,
                    "free_bytes": 1536,
                    "mmap_bytes": 128,
                },
            )
        else:
            row.update(
                errors=0,
                counts={
                    name: count
                    | {
                        "peak": 2,
                        "observations": (i + 1) * 2,
                        "pooled_observations": (i + 1) * 2,
                        "private_observations": 0,
                    }
                    for name in ("total", "source", "mux", "infer", "sink")
                },
            )
        rows.append(row)
    return rows


def write_observation(root, cell, tag, mode, seconds):
    """Finite CPU fixture: one frame per source per second, retained objects."""
    directory = root / "amd" / cell
    directory.mkdir(parents=True, exist_ok=True)
    sources = int(cell.split("_")[0][1:])
    result = {
        "measurement_started_us": 1_000_000,
        "measurement_ended_us": (seconds + 1) * 1_000_000,
        "stopped_us": (seconds + 1) * 1_000_000 + 100_000,
        "status": "complete",
        "sources": sources,
        "measured_seconds": seconds,
        "offered_fps_per_source": 0,
        "measured_frames": sources * seconds,
        "pending_frames": 0,
        "identity_errors": 0,
        "invalid_metadata": 0,
        "objects": sources * seconds,
        "payloads": sources * seconds,
        "source_rates": [1] * sources,
        "source_max_gap_ms": [1000] * sources,
        "pipeline_fps": sources,
        "pipeline_latency_p50_us": None,
        "pipeline_latency_p99_us": None,
    }
    log = directory / (tag + ".log")
    text = "RESULT " + json.dumps(result) + "\n"
    text += "mainstream-migraphx-graph: captures=1 replays=20 ordinary=2 fallbacks=0 disabled=0\n"
    for kind in ("buffers", "api"):
        if mode == "normal" or (kind == "api" and mode != "both"):
            continue
        initial, final = samples(kind)[0], samples(kind)[-1]
        rows = [copy.deepcopy(initial) for _ in range(seconds + 1)] + [final]
        for i, row in enumerate(rows):
            row["monotonic_us"] = (i + 1) * 1_000_000
            if kind == "api":
                for name in (
                    "hip_host",
                    "hip_events",
                    "hip_streams",
                    "hip_graphs",
                    "hip_execs",
                    "hip_external",
                    "hip_mappings",
                    "va_surfaces",
                    "va_contexts",
                    "va_configs",
                    "va_buffers",
                ):
                    row["counts"][name] = row["counts"]["hip_device"].copy()
                row["counts"]["hip_registered_host"] = row["counts"]["surfaces"].copy()
        if kind == "buffers":
            text += "".join("BUFFER_STATS " + json.dumps(row) + "\n" for row in rows)
        else:
            (directory / (tag + ".api.77.jsonl")).write_text(
                "".join(json.dumps(row) + "\n" for row in rows)
            )
    log.write_text(text)
    csv = directory / (tag + ".csv")
    csv.write_text(
        "source,pts,started_us,ended_us,latency_us\n"
        + "".join(
            f"{source},{i},,{i * 1_000_000},\n"
            for i in range(1, seconds + 1)
            for source in range(sources)
        )
    )
    resources = log.with_suffix(".resources.jsonl")
    resources.write_text(
        "".join(
            json.dumps({"pid": 77, "alive": True, "monotonic_us": i * 1_000_000}) + "\n"
            for i in range(1, seconds + 3)
        )
    )
    telemetry = log.with_suffix(".telemetry.jsonl")
    telemetry.write_text("{}\n")
    execution = {
        "pid": 77,
        "returncode": 0,
        "timeout": False,
        "artifacts_unchanged": True,
        "artifacts_sha256": {"binary": "a" * 64},
        "wall_seconds": seconds + 2,
        "files_sha256": {str(p): sha256(p) for p in (log, resources, telemetry)},
    }
    execution_path = log.with_suffix(".execution.json")
    execution_path.write_text(json.dumps(execution))
    files = [log, csv, resources, telemetry, execution_path]
    if mode == "both":
        files.append(directory / (tag + ".api.77.jsonl"))
    return {
        "cell": cell,
        "tag": tag,
        "mode": mode,
        "result": result,
        "execution": execution,
        "files_sha256": {p.name: sha256(p) for p in files},
    }


class ResourceAuditTests(unittest.TestCase):
    def test_creation_and_pool_origins_conserve_their_declared_scope(self):
        rows = samples("api")
        for i, row in enumerate(rows, 1):
            row["surface_creation_observation"] = True
            row["surface_creations"] = {
                "success": i,
                "slots": i * 4,
                "mux_success": i,
                "mux_slots": i * 4,
                "other_success": 0,
                "other_slots": 0,
                "unknown_success": 0,
                "unknown_slots": 0,
                "null_outputs": 0,
            }
            row["gst_pool_origin_observation"] = True
            row["gst_pool_mux"] = row["gst_pool"].copy()
            row["gst_pool_other"] = {key: 0 for key in row["gst_pool"]}
            row["gst_pool_unknown"] = {key: 0 for key in row["gst_pool"]}
        proof = audit_counter_samples(rows, "api", 77, WINDOW, 4)
        self.assertTrue(proof["valid"], proof)
        bad = copy.deepcopy(rows)
        bad[1]["gst_pool_mux"]["success"] += 1
        self.assertFalse(audit_counter_samples(bad, "api", 77, WINDOW, 4)["valid"])
        bad = copy.deepcopy(rows)
        bad[1]["surface_creations"]["mux_success"] += 1
        self.assertFalse(audit_counter_samples(bad, "api", 77, WINDOW, 4)["valid"])
        bad = copy.deepcopy(rows)
        del bad[1]["surface_creations"]["mux_slots"]
        self.assertFalse(audit_counter_samples(bad, "api", 77, WINDOW, 4)["valid"])
        bad = copy.deepcopy(rows)
        bad[1]["surface_observation"] = True
        self.assertFalse(audit_counter_samples(bad, "api", 77, WINDOW, 4)["valid"])

        for value in (None, [], "invalid"):
            bad = copy.deepcopy(rows)
            bad[1]["counts"]["surfaces"] = value
            with self.subTest(surface_counter=value):
                self.assertFalse(audit_counter_samples(bad, "api", 77, WINDOW, 4)["valid"])

    def test_drm_memory_keeps_devices_units_and_duplicate_clients_separate(self):
        client = {
            "drm-driver": "amdgpu",
            "drm-pdev": "0000:03:00.0",
            "drm-client-id": "10",
            "drm-memory-vram": "2 MiB",
            "drm-total-gtt": "4 KiB",
        }
        other = client | {"drm-pdev": "0000:c8:00.0", "drm-memory-vram": "8 KiB"}
        rows = [
            {
                "alive": True,
                "monotonic_us": i * 1_000_000,
                "drm_clients": [client.copy(), client.copy(), other.copy()],
            }
            for i in range(1, 5)
        ]
        proof = audit_drm_samples(rows, WINDOW)
        self.assertEqual(proof["coverage"], "observed")
        self.assertEqual(proof["metrics"]["0000:03:00.0.drm-memory-vram"]["max"], 2 * 1024**2)
        self.assertEqual(proof["metrics"]["0000:c8:00.0.drm-memory-vram"]["max"], 8 * 1024)
        incomplete = copy.deepcopy(rows)
        second = client | {"drm-client-id": "11"}
        second.pop("drm-total-gtt")
        incomplete[0]["drm_clients"].append(second)
        self.assertEqual(audit_drm_samples(incomplete, WINDOW)["coverage"], "partial")
        rows[1]["drm_clients"] = []
        self.assertEqual(audit_drm_samples(rows, WINDOW)["coverage"], "partial")
        rows[1]["drm_clients"] = [client | {"drm-memory-vram": "3 furlongs"}]
        self.assertTrue(audit_drm_samples(rows, WINDOW)["failures"])
        self.assertEqual(audit_drm_samples([], WINDOW)["coverage"], "unmeasured")

    def test_complete_native_protocol_is_rechecked_and_missing_cells_stay_incomplete(self):
        cells = (
            "n1_b1_tracker0",
            "n4_b4_tracker0",
            "n8_b8_tracker0",
            "n4_b4_tracker1",
            "n16_b16_tracker0",
        )
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            entries = []
            for cell in cells:
                entries.append(write_observation(root, cell, "compatibility", "both", 5))
                entries.append(write_observation(root, cell, "sustained-resources", "both", 300))
            for cell in (cells[0], cells[2]):
                for mode in ("normal", "buffers", "both"):
                    for index in range(1, 4):
                        entries.append(
                            write_observation(root, cell, f"overhead-{mode}-{index}", mode, 30)
                        )
            for cell in (cells[0], cells[3], cells[4]):
                entries.append(write_observation(root, cell, "short-loop", "both", 30))
            record = {
                "finished_utc": "fixture",
                "controls": {"MAINSTREAM_MIGRAPHX_GRAPH": "1"},
                "short_clip": {"probe": {"streams": [{"nb_frames": "2"}]}},
                "runs": entries,
            }
            path = root / "diagnostic.json"
            path.write_text(json.dumps(record))
            proof = audit_series(root)
            self.assertTrue(proof["valid"], [(r.get("tag"), r["failures"]) for r in proof["runs"]])
            self.assertEqual(proof["bounds_verdict"], "unassessed")
            record["runs"] = entries[:-1]
            path.write_text(json.dumps(record))
            self.assertFalse(audit_series(root)["valid"])
            record["runs"] = entries
            record["short_clip"]["probe"]["streams"][0]["nb_frames"] = "10000"
            path.write_text(json.dumps(record))
            self.assertFalse(audit_series(root)["valid"])

    def test_missing_or_empty_series_cannot_be_complete(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.assertFalse(audit_series(root)["valid"])
            (root / "diagnostic.json").write_text(json.dumps({"finished_utc": "now", "runs": []}))
            self.assertFalse(audit_series(root)["valid"])

    def test_entry_rechecks_raw_files_results_and_execution(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            entry = write_observation(root, "n1_b1_tracker0", "fixture", "normal", 4)
            log = root / "amd/n1_b1_tracker0/fixture.log"
            text = log.read_text()
            self.assertTrue(audit_entry(root, entry, {})["valid"])
            log.write_text(text + "changed\n")
            self.assertFalse(audit_entry(root, entry, {})["valid"])
            log.write_text(text)
            changed = copy.deepcopy(entry)
            changed["result"]["pipeline_fps"] = 2
            self.assertFalse(audit_entry(root, changed, {})["valid"])
            changed = copy.deepcopy(entry)
            changed["execution"]["pid"] = 88
            self.assertFalse(audit_entry(root, changed, {})["valid"])
            changed = copy.deepcopy(entry)
            changed["tag"] = "../../fixture"
            self.assertFalse(audit_entry(root, changed, {})["valid"])

    def test_complete_counter_window_reports_ranges_without_assuming_a_bound(self):
        for kind in ("api", "buffers"):
            proof = audit_counter_samples(samples(kind), kind, 77, WINDOW, 4)
            self.assertTrue(proof["valid"], proof["failures"])
            self.assertEqual(proof["steady_samples"], 4)
            self.assertEqual(proof["bounds_verdict"], "unassessed")
        self.assertEqual(proof["metrics"]["total.live"]["max"], 2)
        api = audit_counter_samples(samples("api"), "api", 77, WINDOW, 4)
        self.assertEqual(api["coverage"]["surface_objects"], "unmeasured")

    def test_other_or_missing_pid_cannot_supply_api_coverage(self):
        for missing in (False, True):
            rows = samples("api")
            if missing:
                rows[2].pop("pid")
            else:
                rows[2]["pid"] = 88
            self.assertFalse(audit_counter_samples(rows, "api", 77, WINDOW, 4)["valid"])

    def test_clock_coverage_requires_order_full_span_and_regular_samples(self):
        original = samples("api")
        cases = [original[1:], [original[0], original[3], original[5]], copy.deepcopy(original)]
        cases[-1][2]["monotonic_us"] = cases[-1][1]["monotonic_us"]
        # A missing first second exceeds the clock tolerance once shifted further.
        cases[0][0]["monotonic_us"] = 2_600_000
        for rows in cases:
            self.assertFalse(audit_counter_samples(rows, "api", 77, WINDOW, 4)["valid"])

    def test_missing_final_or_unretired_ownership_is_incomplete(self):
        for kind in ("api", "buffers"):
            original = samples(kind)
            self.assertFalse(audit_counter_samples(original[:-1], kind, 77, WINDOW, 4)["valid"])
            original[-1]["counts"]["hip_device" if kind == "api" else "total"]["live"] = 1
            self.assertFalse(audit_counter_samples(original, kind, 77, WINDOW, 4)["valid"])

    def test_lifetime_conservation_counter_reversal_and_pool_membership_are_checked(self):
        rows = samples("api")
        rows[2]["counts"]["hip_device"]["created"] = 1
        self.assertFalse(audit_counter_samples(rows, "api", 77, WINDOW, 4)["valid"])
        rows = samples("api")
        rows[2]["copies"]["d2h_bytes"] = 1
        self.assertFalse(audit_counter_samples(rows, "api", 77, WINDOW, 4)["valid"])
        rows = samples("buffers")
        rows[2]["counts"]["mux"]["private_observations"] = 1
        self.assertFalse(audit_counter_samples(rows, "buffers", 77, WINDOW, 4)["valid"])

    def test_coverage_errors_and_undeclared_scopes_cannot_pass(self):
        for field in (
            "overflows",
            "untracked_releases",
            "binding_overflows",
            "resolution_failures",
        ):
            rows = samples("api")
            rows[-1][field] = 1
            self.assertFalse(audit_counter_samples(rows, "api", 77, WINDOW, 4)["valid"])
        rows = samples("api")
        rows[-1]["gst_pool_observation"] = False
        self.assertFalse(audit_counter_samples(rows, "api", 77, WINDOW, 4)["valid"])

    def test_malformed_counters_and_clocks_return_invalid_evidence(self):
        for value in (None, "clock", True, -1):
            rows = samples("api")
            rows[-1]["monotonic_us"] = value
            self.assertFalse(audit_counter_samples(rows, "api", 77, WINDOW, 4)["valid"])
        rows = samples("api")
        rows[0]["counts"] = None
        self.assertFalse(audit_counter_samples(rows, "api", 77, WINDOW, 4)["valid"])


if __name__ == "__main__":
    unittest.main()
