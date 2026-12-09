#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Audit separate B16 evidence without modifying the four-cell provider series."""

import argparse
import json
import math
import re
import statistics
from pathlib import Path

from direct_metrics import provider_metrics
from environment import sha256
from run_benchmark import PERFORMANCE_CONTROLS

PROVIDER_SOURCE = "src/libs/infer/providers/migraphx/provider_migraphx.c"
TAGS = ("numerical", "preflight", "warmup", "run1", "run2", "run3")


def finite(value):
    try:
        return type(value) in (int, float) and math.isfinite(value)
    except OverflowError:
        return False


def digest(value):
    return isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value) is not None


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def json_file(path):
    return json.loads(Path(path).read_text())


def close(left, right):
    return finite(left) and finite(right) and abs(left - right) <= max(1, abs(right)) * 1e-8


def execution(root, entry, tag, seconds, expected_artifacts):
    log = root / (tag + ".log")
    paths = [
        log,
        *(
            log.with_suffix(suffix)
            for suffix in (".execution.json", ".resources.jsonl", ".telemetry.jsonl")
        ),
    ]
    hashes = entry["files_sha256"]
    require(set(hashes) == {path.name for path in paths}, "raw_file_inventory")
    require(
        all(digest(hashes[p.name]) and sha256(p) == hashes[p.name] for p in paths),
        "raw_file_digest",
    )
    record = json_file(log.with_suffix(".execution.json"))
    require(record == entry["execution"], "execution_content")
    require(
        type(record["returncode"]) is int
        and record["returncode"] == 0
        and record["timeout"] is False
        and record["artifacts_unchanged"] is True,
        "execution_failed",
    )
    require(
        finite(record["wall_seconds"])
        and record["wall_seconds"] >= seconds
        and record["wall_seconds"] > 0,
        "execution_window",
    )
    artifacts = record["artifacts_sha256"]
    by_name = {Path(name).name: value for name, value in artifacts.items()}
    require(len(by_name) == len(artifacts) and by_name == expected_artifacts, "artifact_identity")
    require(all(digest(value) for value in by_name.values()), "artifact_digest")
    files = record["files_sha256"]
    require(
        len(files) == 3
        and {Path(name).name: value for name, value in files.items()}
        == {path.name: sha256(path) for path in paths if path.suffix != ".json"},
        "execution_file_digests",
    )
    command = record["command"]
    binary = "provider_b16_numeric" if tag == "numerical" else "provider_bench"
    require(
        isinstance(command, list) and len(command) == (3 if tag == "numerical" else 6),
        "command_shape",
    )
    require(
        Path(command[0]).name == binary
        and Path(command[1]).suffix == ".onnx"
        and artifacts.get(command[0]) == by_name[binary]
        and artifacts.get(command[1]) == by_name[Path(command[1]).name],
        "command_artifacts",
    )
    if tag != "numerical":
        require(
            command[3] == "16" and int(command[4]) > 10 and command[5] == str(seconds),
            "command_batch_or_duration",
        )
    samples = [
        json.loads(line) for line in log.with_suffix(".resources.jsonl").read_text().splitlines()
    ]
    require(
        type(record["pid"]) is int
        and record["pid"] > 0
        and samples
        and all(type(row.get("pid")) is int and row["pid"] == record["pid"] for row in samples),
        "resource_pid",
    )
    ticks = [row["monotonic_us"] for row in samples if row.get("alive") is True]
    require(
        len(ticks) >= max(1, seconds)
        and all(type(t) is int and t > 0 for t in ticks)
        and all(0 < right - left <= 2500000 for left, right in zip(ticks, ticks[1:]))
        and max(0, seconds - 1, record["wall_seconds"] - 2.5) * 1000000
        <= ticks[-1] - ticks[0]
        <= (record["wall_seconds"] + 0.1) * 1000000,
        "resource_coverage",
    )
    return log.read_text(errors="replace"), (ticks[0], ticks[-1])


def audit_b16(root, package_root, pipeline, direct):
    root, package_root = Path(root), Path(package_root)
    source = root / "diagnostic.json"
    initial = sha256(source)
    result = {
        "valid": False,
        "failures": [],
        "infer_fps": None,
        "valid_run_count": 0,
        "source_sha256": initial,
        "scope": "Separate B16 wrapper binary and numerical/sustained evidence; core series unchanged",
    }
    try:
        record = json_file(source)
        require(record.get("finished_utc"), "unfinished")
        plan, package = record["plan"], record["package"]
        hashes = package["files_sha256"]
        require(
            hashes
            and all(
                not Path(name).is_absolute()
                and ".." not in Path(name).parts
                and digest(value)
                and sha256(package_root / name) == value
                for name, value in hashes.items()
            ),
            "package_digest",
        )
        require(json_file(package_root / "plan.json") == plan, "plan_content")
        required_plan = {
            "compute_precision": "fp16",
            "input_dtype": "float32",
            "capacity": 16,
            "actual_batches": [16],
            "measured_seconds": 300,
            "runs": 3,
            "warmup_seconds": 30,
            "absolute_tolerance": 0.02,
            "relative_tolerance": 0.02,
        }
        require(
            all(plan.get(key) == value for key, value in required_plan.items()), "plan_contract"
        )
        env, provider = pipeline["environment"], direct["provider_artifacts"]
        require(
            plan["model"] == pipeline["model"] == direct["model"]
            and digest(plan["model_sha256"])
            and plan["model_sha256"] == env["model_sha256"] == direct["model_sha256"],
            "model_identity",
        )
        require(
            isinstance(record["runtime_revision"], str)
            and re.fullmatch(r"[0-9a-f]{40}", record["runtime_revision"]) is not None
            and record["runtime_revision"] == env["repo_revision"] == provider["repo_revision"]
            and record["source_sha256"]
            and record["source_sha256"] == env["source_sha256"]
            and digest(record["source_sha256"][PROVIDER_SOURCE])
            and record["source_sha256"][PROVIDER_SOURCE] == provider["provider_source_sha256"],
            "runtime_source_identity",
        )
        library = record["provider_library_sha256"]
        require(
            digest(library) and library == provider["library_sha256"], "provider_library_identity"
        )
        require(
            record["build_configuration"]
            == env["build_configuration"]
            == provider["build_configuration"]
            and digest(record["build_configuration"]["cache_sha256"])
            and record["build_configuration"]["settings"],
            "build_configuration_identity",
        )
        controls = record["controls"]
        require(
            all(
                key in controls
                and key in env["performance_controls"]
                and key in direct["performance_controls"]
                and controls[key]
                == env["performance_controls"][key]
                == direct["performance_controls"][key]
                for key in PERFORMANCE_CONTROLS
            )
            and controls["MAINSTREAM_MIGRAPHX_GRAPH"] == "1",
            "performance_controls_identity",
        )
        binaries = record["binary_sha256"]
        require(
            set(binaries) == {"provider_bench", "provider_b16_numeric"}
            and all(digest(value) for value in binaries.values()),
            "binary_identity",
        )
        commands = record["compile_commands"]
        require(len(commands) == 2, "compile_inventory")
        compile_by_binary = {}
        for binary in binaries:
            matches = [
                command
                for command in commands
                if "-o" in command and Path(command[command.index("-o") + 1]).name == binary
            ]
            require(
                len(matches) == 1
                and any(Path(arg).name == binary + ".c" for arg in matches[0])
                and any(Path(arg).name == "libprovider_migraphx.a" for arg in matches[0]),
                "compile_identity",
            )
            compile_by_binary[binary] = matches[0]
        entries = record["runs"]
        require([entry.get("tag") for entry in entries] == list(TAGS), "run_inventory")
        rates, proofs, prior_end = [], [], 0
        for entry in entries:
            tag = entry["tag"]
            require(
                entry.get("valid") is True and entry.get("failures") == [], "declared_run_failure"
            )
            numerical = tag == "numerical"
            binary = "provider_b16_numeric" if numerical else "provider_bench"
            seconds = (
                0 if numerical else 5 if tag == "preflight" else 30 if tag == "warmup" else 300
            )
            artifacts = {
                binary: binaries[binary],
                plan["model"]: plan["model_sha256"],
                "libprovider_migraphx.a": library,
                binary + ".c": hashes[binary + ".c"],
                "plan.json": hashes["plan.json"],
            }
            text, (begin, end) = execution(root, entry, tag, seconds, artifacts)
            compiled = compile_by_binary[binary]
            require(
                compiled[compiled.index("-o") + 1] == entry["execution"]["command"][0]
                and all(
                    path in compiled
                    for path in entry["execution"]["artifacts_sha256"]
                    if Path(path).name in (binary + ".c", "libprovider_migraphx.a")
                ),
                "compiled_artifact_identity",
            )
            require(begin > prior_end, "overlapping_or_reused_execution")
            prior_end = end
            if numerical:
                prefix = "B16_NUMERICAL_RESULT "
                rows = [
                    json.loads(line[len(prefix) :])
                    for line in text.splitlines()
                    if line.startswith(prefix)
                ]
                require(len(rows) == 1, "numerical_row")
                row = rows[0]
                expected = {
                    "status": "complete",
                    "reference_batch": 1,
                    "batch": 16,
                    "samples": 16,
                    "output_shape": [16, 84, 8400],
                    "compared_values": 16 * 84 * 8400,
                    "mismatched_values": 0,
                    "nonfinite_values": 0,
                    "absolute_tolerance": 0.02,
                    "relative_tolerance": 0.02,
                    "graph_requested": True,
                }
                require(
                    all(
                        row.get(key) == value
                        and (type(row[key]) is type(value) if type(value) in (int, bool) else True)
                        for key, value in expected.items()
                    ),
                    "numerical_contract",
                )
                require(
                    finite(row["max_tolerance_ratio"])
                    and 0 <= row["max_tolerance_ratio"] <= 1
                    and finite(row["max_absolute_error"])
                    and row["max_absolute_error"] >= 0,
                    "numerical_error",
                )
                counters = [
                    {key: int(value) for key, value in re.findall(r"([a-z]+)=(\d+)", line)}
                    for line in text.splitlines()
                    if "mainstream-migraphx-graph:" in line
                ]
                require(
                    counters
                    == [
                        dict(captures=1, replays=n, ordinary=2, fallbacks=0, disabled=0)
                        for n in (24, 9)
                    ],
                    "numerical_graph_calls",
                )
            else:
                parsed = provider_metrics(text, 16, seconds, True)
                require(not parsed["failures"], "provider_timing")
                row = parsed["timing"]
                require(
                    type(row["batch"]) is int
                    and type(row["compiled_batch"]) is int
                    and finite(row["infer_fps"])
                    and finite(row["measured_seconds"])
                    and row["compiled_batch"] == 16
                    and row["batch_policy"] == "actual_batch"
                    and row["output_batch_verified"] is True
                    and type(row["warmup_calls"]) is int
                    and row["warmup_calls"] == 10
                    and type(row["completed_calls"]) is int
                    and parsed["graph_counters"][0]["replays"] == row["completed_calls"] + 8,
                    "provider_shape_or_call_conservation",
                )
                if tag.startswith("run"):
                    rates.append(parsed["infer_fps"])
            require(row == entry["result"], "result_differs_from_log")
            proofs.append({"tag": tag, "files_sha256": entry["files_sha256"], "result": row})
        summary = record["summary"]
        require(
            type(summary["valid_run_count"]) is int
            and summary["valid_run_count"] == 3
            and close(summary["infer_fps"], statistics.median(rates))
            and close(summary["min"], min(rates))
            and close(summary["max"], max(rates)),
            "summary_differs_from_runs",
        )
        require(sha256(source) == initial, "input_changed_during_audit")
        result.update(
            valid=True,
            infer_fps=statistics.median(rates),
            valid_run_count=3,
            min=min(rates),
            max=max(rates),
            runs=proofs,
            runtime_revision=record["runtime_revision"],
            model_sha256=plan["model_sha256"],
            provider_library_sha256=library,
            supplemental_binary_sha256=binaries,
            core_provider_artifacts=provider,
            package_revision=package.get("revision"),
        )
    except (
        OSError,
        ValueError,
        TypeError,
        KeyError,
        AttributeError,
        IndexError,
        OverflowError,
    ) as error:
        result["failures"].append(str(error))
    return result


def main():
    from compare_e2e import audit_runtime
    from direct_audit import audit_series

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--package", required=True, type=Path)
    parser.add_argument("--core-root", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    if args.output.exists():
        parser.error("preserve the existing audit; choose a new output path")
    direct_path = args.core_root / "amd/direct-results.json"
    pipeline_path = args.core_root / "amd/e2e-manifest.json"
    initial = {str(path): sha256(path) for path in (direct_path, pipeline_path)}
    pipeline = audit_runtime(args.core_root, "amd")
    core = audit_series(args.core_root, "amd", 300)
    require(
        not pipeline["errors"]
        and len(pipeline["entries"]) == 10
        and all(entry["summary"]["valid"] for entry in pipeline["entries"].values()),
        "invalid_core_pipeline",
    )
    require(
        not core["errors"]
        and len(core["cells"]) == 5
        and all(
            not value["failures"]
            for name, value in core["cells"].items()
            if name != "n16_b16_tracker0"
        ),
        "invalid_core_direct",
    )
    proof = audit_b16(args.root, args.package, pipeline["manifest"], json_file(direct_path))
    if any(sha256(Path(path)) != value for path, value in initial.items()):
        proof.update(valid=False, infer_fps=None)
        proof["failures"].append("core_inputs_changed_during_audit")
    proof["core_direct_sha256"] = sha256(direct_path)
    proof["core_pipeline_sha256"] = sha256(args.core_root / "amd/e2e-manifest.json")
    args.output.write_text(json.dumps(proof, indent=2) + "\n")
    print(
        json.dumps(
            {key: proof[key] for key in ("valid", "failures", "infer_fps", "valid_run_count")}
        )
    )
    raise SystemExit(not proof["valid"])


if __name__ == "__main__":
    main()
