# SPDX-License-Identifier: Apache-2.0
import copy
import json
import tempfile
import unittest
from pathlib import Path

from b16_audit import audit_b16
from environment import sha256
from run_benchmark import PERFORMANCE_CONTROLS


class B16AuditTests(unittest.TestCase):
    def fixture(self, root):
        package = root / "package"
        package.mkdir()
        plan = dict(
            model="model.onnx",
            model_sha256="a" * 64,
            compute_precision="fp16",
            input_dtype="float32",
            capacity=16,
            actual_batches=[16],
            measured_seconds=300,
            runs=3,
            warmup_seconds=30,
            absolute_tolerance=0.02,
            relative_tolerance=0.02,
        )
        (package / "plan.json").write_text(json.dumps(plan))
        for name in ("provider_bench.c", "provider_b16_numeric.c"):
            (package / name).write_text("/* declared source */\n")
        hashes = {p.name: sha256(p) for p in package.iterdir()}
        controls = dict.fromkeys(PERFORMANCE_CONTROLS)
        controls["MAINSTREAM_MIGRAPHX_GRAPH"] = "1"
        sources = {"src/libs/infer/providers/migraphx/provider_migraphx.c": "c" * 64}
        configuration = dict(cache_sha256="d" * 64, settings={"CMAKE_BUILD_TYPE": "Release"})
        provider = dict(
            repo_revision="1" * 40,
            provider_source_sha256="c" * 64,
            library_sha256="e" * 64,
            build_configuration=configuration,
        )
        pipeline = dict(
            model="model.onnx",
            environment=dict(
                repo_revision="1" * 40,
                model_sha256="a" * 64,
                source_sha256=sources,
                build_configuration=configuration,
                performance_controls=controls,
            ),
        )
        direct = dict(
            model="model.onnx",
            model_sha256="a" * 64,
            provider_artifacts=provider,
            performance_controls=controls,
        )
        record = dict(
            finished_utc="finished",
            runtime_revision="1" * 40,
            plan=plan,
            package=dict(revision="new-wrapper", files_sha256=hashes),
            source_sha256=sources,
            provider_library_sha256="e" * 64,
            build_configuration=configuration,
            controls=controls,
            binary_sha256=dict(provider_bench="b" * 64, provider_b16_numeric="f" * 64),
            compile_commands=[],
            runs=[],
        )
        for binary in ("provider_bench", "provider_b16_numeric"):
            record["compile_commands"].append(
                [
                    "cc",
                    "/bundle/" + binary + ".c",
                    "/release/libprovider_migraphx.a",
                    "-o",
                    "/bin/" + binary,
                ]
            )
        numerical = dict(
            status="complete",
            reference_batch=1,
            batch=16,
            samples=16,
            output_shape=[16, 84, 8400],
            compared_values=16 * 84 * 8400,
            mismatched_values=0,
            nonfinite_values=0,
            absolute_tolerance=0.02,
            relative_tolerance=0.02,
            max_absolute_error=0.001,
            max_tolerance_ratio=0.05,
            graph_requested=True,
        )
        for index, (tag, seconds) in enumerate(
            (
                ("numerical", 1),
                ("preflight", 5),
                ("warmup", 30),
                ("run1", 300),
                ("run2", 300),
                ("run3", 300),
            )
        ):
            is_numeric = tag == "numerical"
            binary = "provider_b16_numeric" if is_numeric else "provider_bench"
            result = (
                numerical
                if is_numeric
                else dict(
                    status="complete",
                    batch=16,
                    compiled_batch=16,
                    batch_policy="actual_batch",
                    output_batch_verified=True,
                    warmup_calls=10,
                    completed_calls=100 * seconds,
                    measured_seconds=seconds,
                    infer_fps=1600,
                    graph_requested=True,
                    input_device=True,
                    output_device=True,
                )
            )
            prefix = "B16_NUMERICAL_RESULT " if is_numeric else "PROVIDER_RESULT "
            counters = [24, 9] if is_numeric else [100 * seconds + 8]
            text = (
                prefix
                + json.dumps(result)
                + "\n"
                + "".join(
                    f"mainstream-migraphx-graph: captures=1 replays={value} ordinary=2 fallbacks=0 disabled=0\n"
                    for value in counters
                )
            )
            log = root / (tag + ".log")
            log.write_text(text)
            resources = log.with_suffix(".resources.jsonl")
            resources.write_text(
                "".join(
                    json.dumps(
                        dict(
                            pid=9,
                            alive=True,
                            monotonic_us=1000000 + index * 1000000000 + i * 1000000,
                        )
                    )
                    + "\n"
                    for i in range(seconds + 2)
                )
            )
            telemetry = log.with_suffix(".telemetry.jsonl")
            telemetry.write_text("{}\n")
            artifacts = {
                "/bin/" + binary: record["binary_sha256"][binary],
                "/assets/model.onnx": "a" * 64,
                "/release/libprovider_migraphx.a": "e" * 64,
                "/bundle/" + binary + ".c": hashes[binary + ".c"],
                "/bundle/plan.json": hashes["plan.json"],
            }
            command = ["/bin/" + binary, "/assets/model.onnx", "/cache"]
            if not is_numeric:
                command += ["16", "1000", str(seconds)]
            execution = dict(
                command=command,
                pid=9,
                returncode=0,
                timeout=False,
                wall_seconds=seconds + 2,
                artifacts_unchanged=True,
                artifacts_sha256=artifacts,
                files_sha256={"/native/" + p.name: sha256(p) for p in (log, resources, telemetry)},
            )
            log.with_suffix(".execution.json").write_text(json.dumps(execution))
            entry = dict(tag=tag, result=result, execution=execution, valid=True, failures=[])
            entry["files_sha256"] = {
                p.name: sha256(p)
                for p in (log, resources, telemetry, log.with_suffix(".execution.json"))
            }
            record["runs"].append(entry)
        record["summary"] = dict(valid_run_count=3, infer_fps=1600, min=1600, max=1600)
        (root / "diagnostic.json").write_text(json.dumps(record))
        return package, pipeline, direct, record

    def test_isolated_b16_is_reaudited_without_relabeling_core_wrapper(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            package, pipeline, direct, _ = self.fixture(root)
            original = copy.deepcopy(direct)
            result = audit_b16(root, package, pipeline, direct)
            self.assertTrue(result["valid"], result)
            self.assertEqual(result["infer_fps"], 1600)
            self.assertEqual(result["valid_run_count"], 3)
            self.assertEqual(direct, original)
            (root / "run2.log").write_text("replaced")
            self.assertFalse(audit_b16(root, package, pipeline, direct)["valid"])

    def test_shape_numerics_identity_and_full_sustained_windows_are_required(self):
        for case in (
            "missing",
            "duplicate",
            "source",
            "library",
            "model",
            "controls",
            "plan",
            "numerical",
            "bool_counter",
            "partial",
            "short",
            "clock",
            "pid",
            "artifact",
            "timeout",
            "summary",
            "graph",
        ):
            with self.subTest(case=case), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                package, pipeline, direct, record = self.fixture(root)
                tag = "numerical" if case in ("numerical", "bool_counter") else "run2"
                entry = next(row for row in record["runs"] if row["tag"] == tag)
                log = root / (tag + ".log")
                if case == "missing":
                    record["runs"].pop()
                elif case == "duplicate":
                    record["runs"][-1] = record["runs"][-2]
                elif case == "source":
                    record["source_sha256"] = {}
                elif case == "library":
                    record["provider_library_sha256"] = "0" * 64
                elif case == "model":
                    direct["model_sha256"] = "0" * 64
                elif case == "controls":
                    record["controls"]["MAINSTREAM_MIGRAPHX_GRAPH"] = "0"
                elif case == "plan":
                    (package / "plan.json").write_text("{}")
                elif case == "numerical":
                    entry["result"]["mismatched_values"] = 1
                elif case == "bool_counter":
                    entry["result"]["mismatched_values"] = False
                elif case == "partial":
                    entry["result"]["compiled_batch"] = 4
                elif case == "short":
                    entry["result"]["measured_seconds"] = 299
                elif case == "clock":
                    log.with_suffix(".resources.jsonl").write_text(
                        json.dumps(dict(pid=9, alive=True, monotonic_us=1)) + "\n"
                    )
                elif case == "pid":
                    entry["execution"]["pid"] = 10
                elif case == "artifact":
                    entry["execution"]["artifacts_sha256"]["/assets/model.onnx"] = "0" * 64
                elif case == "timeout":
                    entry["execution"]["timeout"] = True
                elif case == "summary":
                    record["summary"]["infer_fps"] = 9999
                elif case == "graph":
                    log.write_text(log.read_text().replace("ordinary=2", "ordinary=3"))
                if case in ("numerical", "bool_counter", "partial", "short"):
                    prefix = "B16_NUMERICAL_RESULT " if tag == "numerical" else "PROVIDER_RESULT "
                    text = log.read_text().splitlines()
                    text[0] = prefix + json.dumps(entry["result"])
                    log.write_text("\n".join(text) + "\n")
                entry["execution"]["files_sha256"] = {
                    "/native/" + p.name: sha256(p)
                    for p in (
                        log,
                        log.with_suffix(".resources.jsonl"),
                        log.with_suffix(".telemetry.jsonl"),
                    )
                }
                log.with_suffix(".execution.json").write_text(json.dumps(entry["execution"]))
                entry["files_sha256"] = {
                    p.name: sha256(p)
                    for p in (
                        log,
                        log.with_suffix(".resources.jsonl"),
                        log.with_suffix(".telemetry.jsonl"),
                        log.with_suffix(".execution.json"),
                    )
                }
                (root / "diagnostic.json").write_text(json.dumps(record))
                result = audit_b16(root, package, pipeline, direct)
                self.assertFalse(result["valid"], result)
                self.assertIsNone(result["infer_fps"])


if __name__ == "__main__":
    unittest.main()
