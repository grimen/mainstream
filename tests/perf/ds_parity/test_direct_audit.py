# SPDX-License-Identifier: Apache-2.0
import json
import tempfile
import unittest
from pathlib import Path

from direct_audit import audit_run, audit_series
from direct_metrics import CELLS
from environment import sha256


class DirectAuditTests(unittest.TestCase):
    def fixture(self, root, name="n4_b4_tracker0", tag="direct1", seconds=300, runtime="nvidia"):
        cell = root / runtime / name
        cell.mkdir(parents=True, exist_ok=True)
        log = cell / (tag + ".log")
        batch = int(name.split("_")[1][1:])
        log.write_text(
            f"Input inference shape : images={batch}x3x640x640\nData transfers: Disabled\nCUDA Graph: Disabled\nThroughput: 100 qps\nTotal Host Walltime: {seconds}.004 s\n&&&& PASSED TensorRT.trtexec\n"
        )
        if runtime == "amd":
            value = {
                "status": "complete",
                "batch": batch,
                "warmup_calls": 10,
                "completed_calls": 100 * seconds,
                "measured_seconds": seconds,
                "infer_fps": 100 * batch,
                "graph_requested": True,
                "input_device": True,
                "output_device": True,
            }
            log.write_text(
                "PROVIDER_RESULT "
                + json.dumps(value)
                + "\nmainstream-migraphx-graph: captures=1 replays=108 ordinary=2 fallbacks=0 disabled=0\n"
            )
        resources = log.with_suffix(".resources.jsonl")
        resources.write_text(
            "".join(
                json.dumps(
                    {"monotonic_us": 1000000 + i * 1000000, "rss_kib": 10, "pid": 9, "alive": True}
                )
                + "\n"
                for i in range(seconds + 2)
            )
        )
        telemetry = log.with_suffix(".telemetry.jsonl")
        telemetry.write_text("{}\n")
        execution = {
            "pid": 9,
            "returncode": 0,
            "timeout": False,
            "wall_seconds": seconds + 2,
            "artifacts_unchanged": True,
            "artifacts_sha256": (
                {str(Path("/benchmark") / runtime / name / "model.engine"): "e" * 64}
                if runtime == "nvidia"
                else {
                    "/benchmark/bin/provider_bench": "b" * 64,
                    "/benchmark/assets/model.onnx": "m" * 64,
                }
            ),
            "files_sha256": {
                str(Path("/benchmark") / runtime / name / p.name): sha256(p)
                for p in (log, resources, telemetry)
            },
        }
        record = log.with_suffix(".execution.json")
        record.write_text(json.dumps(execution))
        return {
            "returncode": 0,
            "infer_fps": 100 * batch,
            "log_sha256": sha256(log),
            "execution": {"record": execution, "sha256": sha256(record)},
        }

    def bind_engine(self, root, name, model="model.onnx", model_sha256="m" * 64):
        """Leave the build log and record a completed engine build writes."""
        cell = root / "nvidia" / name
        log = cell / "engine-build.log"
        log.write_text(
            "&&&& PASSED TensorRT.trtexec [TensorRT v101600] # trtexec "
            f"--onnx=/benchmark/assets/{model} "
            f"--saveEngine=/benchmark/nvidia/{name}/model.engine --fp16 --skipInference\n"
        )
        record = cell / "engine-build.json"
        record.write_text(
            json.dumps(
                {
                    "schema": 1,
                    "cell": name,
                    "model": model,
                    "model_sha256": model_sha256,
                    "engine_sha256": "e" * 64,
                    "build_log": log.name,
                    "build_log_sha256": sha256(log),
                }
            )
        )
        return {"record_sha256": sha256(record)}

    def series(self, root, bind=True):
        result = {
            "runtime": "nvidia",
            "harness_unchanged": True,
            "harness_sha256": {"tool": "digest"},
            "model": "model.onnx",
            "model_sha256": "m" * 64,
            "seconds": 300,
            "cells": [],
        }
        for name in CELLS:
            warm = self.fixture(root, name, "direct0", 30)
            runs = [self.fixture(root, name, "direct" + str(i)) for i in range(1, 4)]
            cell = {"cell": name, "warmup": warm, "runs": runs, "infer_fps": runs[0]["infer_fps"]}
            if bind:
                cell["engine_binding"] = self.bind_engine(root, name)
            result["cells"].append(cell)
        path = root / "nvidia/direct-results.json"
        path.write_text(json.dumps(result))
        return result, path

    def test_reference_rates_require_an_engine_built_from_the_pinned_model(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.series(root, bind=False)
            audited = audit_series(root, "nvidia")
            self.assertEqual(audited["engine_binding"], "unbound")
            self.assertTrue(all(c["infer_fps"] is None for c in audited["cells"].values()))
            self.assertIn("engine_unbound", audited["cells"][CELLS[0]]["failures"])
            # Evidence that predates build records stays auditable, labelled as unbound.
            audited = audit_series(root, "nvidia", allow_unbound_engine=True)
            self.assertEqual(audited["engine_binding"], "unbound")
            self.assertTrue(all(c["infer_fps"] is not None for c in audited["cells"].values()))
            self.assertEqual(audited["cells"][CELLS[0]]["engine_binding"]["status"], "unbound")
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            result, path = self.series(root)
            self.assertEqual(audit_series(root, "nvidia")["engine_binding"], "bound")
            # The same engine, but its build record is for other model bytes.
            result["model_sha256"] = "0" * 64
            path.write_text(json.dumps(result))
            audited = audit_series(root, "nvidia", allow_unbound_engine=True)
            self.assertEqual(audited["engine_binding"], "mismatch")
            self.assertTrue(all(c["infer_fps"] is None for c in audited["cells"].values()))

    def test_relocated_evidence_is_reparsed_and_rehashed(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            run = self.fixture(root)
            result = audit_run(root, "nvidia", "n4_b4_tracker0", run, "direct1", 300, False)
            self.assertEqual(result["failures"], [])
            self.assertIsNotNone(result["infer_fps"])
            (root / "nvidia/n4_b4_tracker0/direct1.log").write_text("changed")
            result = audit_run(root, "nvidia", "n4_b4_tracker0", run, "direct1", 300, False)
            self.assertIsNone(result["infer_fps"])
            self.assertIn("log_digest", result["failures"])

    def test_summary_cannot_replace_failed_or_changed_execution(self):
        for change in (
            "rate",
            "resources",
            "record",
            "missing",
            "timeout",
            "artifact",
            "wrong_artifact",
        ):
            with self.subTest(change=change), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                run = self.fixture(root)
                cell = root / "nvidia/n4_b4_tracker0"
                if change == "rate":
                    run["infer_fps"] = 500
                elif change == "resources":
                    (cell / "direct1.resources.jsonl").write_text("{}\n")
                elif change == "record":
                    (cell / "direct1.execution.json").write_text("{}")
                elif change == "missing":
                    (cell / "direct1.execution.json").unlink()
                else:
                    if change == "wrong_artifact":
                        run["execution"]["record"]["artifacts_sha256"] = {
                            "/benchmark/nvidia/n1_b1_tracker0/model.engine": "e" * 64
                        }
                    run["execution"]["record"]["timeout"] = change == "timeout"
                    run["execution"]["record"]["artifacts_unchanged"] = change != "artifact"
                    path = cell / "direct1.execution.json"
                    path.write_text(json.dumps(run["execution"]["record"]))
                    run["execution"]["sha256"] = sha256(path)
                result = audit_run(root, "nvidia", "n4_b4_tracker0", run, "direct1", 300, False)
                self.assertIsNone(result["infer_fps"])
                self.assertTrue(result["failures"])

    def test_recomputed_short_window_still_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            run = self.fixture(root)
            cell = root / "nvidia/n4_b4_tracker0"
            path = cell / "direct1.log"
            path.write_text(path.read_text().replace("300.004", "299"))
            run["log_sha256"] = sha256(path)
            execution = run["execution"]["record"]
            execution["files_sha256"]["/benchmark/nvidia/n4_b4_tracker0/direct1.log"] = sha256(path)
            record = cell / "direct1.execution.json"
            record.write_text(json.dumps(execution))
            run["execution"]["sha256"] = sha256(record)
            self.assertIsNone(
                audit_run(root, "nvidia", "n4_b4_tracker0", run, "direct1", 300, False)["infer_fps"]
            )

    def test_resource_subset_does_not_cover_the_execution(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            run = self.fixture(root)
            path = root / "nvidia/n4_b4_tracker0/direct1.resources.jsonl"
            path.write_text("\n".join(path.read_text().splitlines()[-300:]) + "\n")
            execution = run["execution"]["record"]
            execution["files_sha256"][
                "/benchmark/nvidia/n4_b4_tracker0/direct1.resources.jsonl"
            ] = sha256(path)
            record = path.parent / "direct1.execution.json"
            record.write_text(json.dumps(execution))
            run["execution"]["sha256"] = sha256(record)
            audited = audit_run(root, "nvidia", "n4_b4_tracker0", run, "direct1", 300, False)
            self.assertIn("resource_coverage", audited["failures"])
            self.assertIsNone(audited["infer_fps"])

    def test_provider_raw_output_residency_is_rechecked(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            run = self.fixture(root, tag="provider1", runtime="amd")
            self.assertEqual(
                audit_run(root, "amd", "n4_b4_tracker0", run, "provider1", 300, True)["failures"],
                [],
            )
            path = root / "amd/n4_b4_tracker0/provider1.log"
            path.write_text(
                path.read_text().replace('"output_device": true', '"output_device": false')
            )
            run["log_sha256"] = sha256(path)
            execution = run["execution"]["record"]
            execution["files_sha256"]["/benchmark/amd/n4_b4_tracker0/provider1.log"] = sha256(path)
            record = path.with_suffix(".execution.json")
            record.write_text(json.dumps(execution))
            run["execution"]["sha256"] = sha256(record)
            self.assertIsNone(
                audit_run(root, "amd", "n4_b4_tracker0", run, "provider1", 300, True)["infer_fps"]
            )

    def test_sustained_series_recomputes_each_median_and_requires_warmup(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            result, path = self.series(root)
            audited = audit_series(root, "nvidia")
            self.assertEqual(audited["errors"], [])
            self.assertTrue(all(c["infer_fps"] is not None for c in audited["cells"].values()))
            result["cells"][0]["infer_fps"] += 1
            path.write_text(json.dumps(result))
            self.assertIsNone(audit_series(root, "nvidia")["cells"][CELLS[0]]["infer_fps"])
            result["cells"][0]["infer_fps"] -= 1
            result["cells"][0]["warmup"]["returncode"] = 1
            path.write_text(json.dumps(result))
            self.assertIsNone(audit_series(root, "nvidia")["cells"][CELLS[0]]["infer_fps"])
            result["cells"].pop()
            path.write_text(json.dumps(result))
            audited = audit_series(root, "nvidia")
            self.assertIn("incomplete_or_duplicate_matrix", audited["errors"])
            self.assertTrue(all(c["infer_fps"] is None for c in audited["cells"].values()))


if __name__ == "__main__":
    unittest.main()
