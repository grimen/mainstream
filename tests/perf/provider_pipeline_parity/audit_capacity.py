#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Re-audit the separate mux16/infer8 supplement against canonical runtime evidence."""

# ruff: noqa: E402
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

from audit_checks import AuditError, archived_path, require, require_at
from n16_capacity import CELL, capacity_summary
from run_comparison import LEGACY, gpu_evidence
from stage_summary import stage_costs

sys.path.insert(0, str(LEGACY))
from direct_metrics import provider_metrics
from environment import sha256
from resource_audit import audit_counter_samples
from run_e2e import validate_csv, validate_pgie, validate_result
from stage_receipts import validate_receipts


def load(path):
    return json.loads(path.read_text())


def main():
    output, canonical_output = (Path(arg).resolve() for arg in sys.argv[1:3])
    record, canonical_record = (
        load(output / "ARCHIVE.json"),
        load(canonical_output / "ARCHIVE.json"),
    )
    require(sha256(output / record["archive"]) == record["sha256"], "archive digest mismatch")
    require(
        sha256(canonical_output / canonical_record["archive"]) == canonical_record["sha256"],
        "canonical archive digest mismatch",
    )
    checks = []
    with tempfile.TemporaryDirectory() as name:
        root = Path(name)
        subprocess.run(
            ["tar", "--zstd", "-xf", str(output / record["archive"]), "-C", name], check=True
        )
        actual = {str(p.relative_to(root)): sha256(p) for p in root.rglob("*") if p.is_file()}
        require(actual == load(output / "FILES.json"), "archive members differ from FILES.json")
        omitted = load(root / "OMITTED-INPUTS.json")
        subprocess.run(
            [
                "tar",
                "--zstd",
                "-xf",
                str(canonical_output / canonical_record["archive"]),
                "-C",
                name,
                "./sustained-r1/final-comparison.json",
            ],
            check=True,
        )
        canonical_path = root / "sustained-r1/final-comparison.json"
        canonical = load(canonical_path)
        case = root / "run-r1"
        data = load(case / "capacity-comparison.json")
        require(
            data["complete"] and data["baseline_sha256"] == sha256(canonical_path),
            "incomplete supplement or different canonical manifest",
        )
        for key in ("full_source_closure", "plugins", "assets"):
            require(data["identity"][key] == canonical["identity"][key], key, "differs")
        require(
            set(data["identity"]["binaries"].values())
            == set(canonical["identity"]["binaries"].values()),
            "benchmark binaries differ from the canonical run",
        )
        for native, digest in data["identity"]["binaries"].items():
            native = Path(native)
            require(native.parent.name == "bin" and native.parents[1].name == case.name, native)
            require_at(actual, case.relative_to(root) / "bin" / native.name, digest, "binary")
        # The supplement controllers ran from, and are archived in, the native bin directory.
        natives = [Path(key) for key in data["external_controllers"] if Path(key).is_absolute()]
        require(len(natives) == 1 and natives[0].parent.name == "bin", "supplement controller path")
        native_root = natives[0].parents[1]
        for key, digest in data["external_controllers"].items():
            require_at(actual, Path("bin") / Path(key).name, digest, "controller")
        require(data["controls"] == canonical["performance_controls"], "controls differ")
        for file, digest in data["identity"]["assets"].items():
            key = str((case / "assets" / file).relative_to(root))
            require((actual.get(key) or omitted.get(key)) == digest, key)
        pgie = case / "amd" / CELL / "pgie.txt"
        require(sha256(pgie) == data["identity"]["pgie"][CELL], "PGIE configuration changed")
        for row in data["rows"]:
            require(
                row["valid"] and not row["failures"] and row["capacity"] == 8,
                row["evidence"],
                "invalid row",
            )
            path = case / row["evidence"]
            require(sha256(path) == row["evidence_sha256"], path, "evidence digest")
            evidence = load(path)
            text = path.with_suffix(".log").read_text()
            if row["kind"] in ("provider", "provider_warmup"):
                require(sha256(path.with_suffix(".log")) == evidence["log_sha256"], path, "log")
                require(
                    sha256(path.with_suffix(".resources.jsonl")) == evidence["resources_sha256"],
                    path,
                    "resource journal",
                )
                parsed = provider_metrics(text, 8, row["seconds"], True)
                require(
                    not parsed["failures"] and evidence["returncode"] == 0, path, parsed["failures"]
                )
                require(row["rate"] == parsed["infer_fps"], path, "recorded rate")
            else:
                result = evidence["result"]
                fps = row.get("fps", 0)
                require(evidence["returncode"] == 0 and not evidence["failures"], path, "failed")
                require(row["rate"] == result["pipeline_fps"], path, "recorded rate")
                require(evidence["controls"] == data["controls"], path, "controls")
                require(row["sources"] == 16 and row["mux_batch"] == 16, path, "graph shape")
                errors = validate_result(result, 16, row["seconds"], fps)
                require(not errors, path, errors)
                errors = validate_csv(path.with_suffix(".csv"), result, fps)
                require(not errors, path, errors)
                for item in evidence["files"].values():
                    require(sha256(case / item["path"]) == item["sha256"], item["path"])
                errors = validate_pgie(
                    pgie, Path(evidence["command"][3]).parents[2], "yolov8s.onnx", 8
                )
                require(not errors, path, errors)
                require(evidence["command"][4:7] == ["16", "16", "0"], path, "command shape")
                graphs = [
                    dict(
                        (key, int(value))
                        for key, value in re.findall(
                            r"(captures|replays|fallbacks|disabled)=(\d+)", line
                        )
                    )
                    for line in text.splitlines()
                    if line.startswith("mainstream-migraphx-graph:")
                ]
                require(
                    graphs
                    and all(
                        graph["captures"] == 1
                        and graph["replays"] > 0
                        and graph["fallbacks"] == 0
                        and graph["disabled"] == 0
                        for graph in graphs
                    ),
                    path,
                    "graph replay coverage",
                )
                costs = stage_costs(text, 8)
                gpu = gpu_evidence(text)
                require(
                    not gpu["failures"]
                    and costs["executed_samples"] == sum(r["samples"] for r in gpu["counters"]),
                    path,
                    "GPU decode sample coverage",
                )
                require(
                    costs["executed_samples"] >= result["measured_frames"],
                    path,
                    "primary sample coverage",
                )
                require(
                    result["zero_copy_ratio"] == 1 and result["va_host_bridges"] == 0,
                    path,
                    "device input coverage",
                )
                require(
                    evidence["compiled_cache"] == evidence["compiled_cache_after"],
                    path,
                    "compiled cache changed",
                )
                if "api_counters_file" in evidence:
                    item = evidence["api_counters_file"]
                    require(sha256(case / item["path"]) == item["sha256"], item["path"])
                    samples = [
                        json.loads(line) for line in (case / item["path"]).read_text().splitlines()
                    ]
                    proof = audit_counter_samples(
                        samples, "api", evidence["process_pid"], result, row["seconds"]
                    )
                    require(proof["valid"], path, proof["failures"])
            checks.append(
                dict(kind=row["kind"], run=row["run"], rate=row["rate"], raw_verified=True)
            )
        finite = data["finite"]
        log = case / "finite.log"
        receipts = validate_receipts(log.read_text(), 16, finite["frames"], 8, "amd")
        require(receipts["valid"], log, receipts["failures"])
        require(not gpu_evidence(log.read_text())["failures"], log, "GPU decode coverage")
        require(
            finite["execution"]["returncode"] == 0 and finite["execution"]["artifacts_unchanged"],
            "finite execution failed or changed its inputs",
        )
        require(omitted["run-r1/finite.mp4"] == finite["clip_sha256"], "finite clip digest")
        for native, digest in finite["execution"]["files_sha256"].items():
            require_at(actual, archived_path(native, native_root), digest, "finite output")
        summary = capacity_summary(
            [row for row in data["rows"] if row["kind"] in ("pipeline", "provider")]
        )
        require(summary == data["summary"], "recorded summary differs from the recomputed one")
        if data["sustained"]:
            require(summary["status"] == "complete", "sustained supplement is incomplete")
        else:
            require(data["outcome"] == "no useful diagnostic gain", "unexpected outcome")
    result = dict(
        archive_sha256=record["sha256"],
        canonical_archive_sha256=canonical_record["sha256"],
        every_member_hashed=True,
        actual_inference_capacity=8,
        mux_batch=16,
        sources=16,
        summary=summary,
        checks=checks,
        limitations=[
            "Latency and resource preflights are thirty-second observations.",
            "Canonical runtime/source artifacts are retained in the linked canonical archive.",
        ],
    )
    (output / "AUDIT.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result))


if __name__ == "__main__":
    try:
        main()
    except AuditError as error:
        raise SystemExit(f"audit_capacity: {error}") from error
