#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Recompute final useful rates and validate archived raw measurement cohorts."""

# ruff: noqa: E402
import argparse
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

from audit_checks import (
    AuditError,
    archived_path,
    closure_differences,
    commit_closure,
    declared_seconds,
    option_value,
    require,
    require_at,
    resolve_commit,
)
from final_protocol import CONTROLS, SOURCE_TREES, execution_plan, source_closure
from run_comparison import CELLS, LEGACY, effective_batch, gpu_evidence, summarize
from summarize_final import derive, differences

sys.path.insert(0, str(LEGACY))
from direct_metrics import provider_metrics
from environment import sha256
from resource_audit import audit_counter_samples
from run_e2e import validate_csv, validate_result
from stage_receipts import validate_receipts


def load(path):
    return json.loads(path.read_text())


PLUGINS = Path("source/build/release/gst-plugins")
CONTROLLER = Path("source/tests/perf/provider_pipeline_parity")
# Follow-ups ran before the sustained controller was frozen; the archive keeps
# the controller files they hashed in this separate directory.
FOLLOWUP_CONTROLLER = Path("followup-controller-source")


def runtime_commit(checkout, revision, measured):
    """Compare the measured source closure with the commit ARCHIVE.json names."""
    commit = resolve_commit(checkout, revision)
    if commit is None:
        print(
            f"audit_final: runtime commit {revision} is not in {checkout}; "
            "fetch it to verify the measured sources against it (check skipped)",
            file=sys.stderr,
        )
        return
    changed = closure_differences(
        measured, commit_closure(checkout, commit, SOURCE_TREES, source_closure)
    )
    require(not changed, "measured sources differ from runtime commit", revision, changed[:10])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument(
        "--checkout",
        type=Path,
        default=Path(__file__).resolve().parents[3],
        help="git checkout used to verify the recorded runtime commit",
    )
    args = parser.parse_args()
    output = args.output.resolve()
    record = load(output / "ARCHIVE.json")
    require(sha256(output / record["archive"]) == record["sha256"], "archive digest mismatch")
    checks = []
    with tempfile.TemporaryDirectory() as name:
        root = Path(name)
        subprocess.run(
            ["tar", "--zstd", "-xf", str(output / record["archive"]), "-C", name], check=True
        )
        actual = {str(p.relative_to(root)): sha256(p) for p in root.rglob("*") if p.is_file()}
        require(actual == load(output / "FILES.json"), "archive members differ from FILES.json")
        omitted = load(root / "OMITTED-INPUTS.json")

        def artifact(path, digest):
            path = path.relative_to(root)
            require((actual.get(str(path)) or omitted.get(str(path))) == digest, path)

        def identity(case, data, controller):
            frozen = data["identity"]
            for path, digest in frozen["full_source_closure"].items():
                require(sha256(root / "source" / path) == digest, path)
            for name, digest in frozen["plugins"].items():
                require_at(actual, PLUGINS / name, digest, "plugin")
            for native, digest in frozen["binaries"].items():
                native = Path(native)
                require(native.parent.name == "bin" and native.parents[1].name == case.name, native)
                require_at(actual, case.relative_to(root) / "bin" / native.name, digest, "binary")
            for name, digest in frozen["final_controller"].items():
                require_at(actual, controller / name, digest, "controller")
            require_at(actual, "bin/resource_observer.so", frozen["resource_observer"], "observer")
            require(
                frozen["build"]["cache_sha256"]
                == sha256(root / "source/build/release/CMakeCache.txt"),
                "build cache digest mismatch",
            )
            for path, digest in frozen["assets"].items():
                artifact(case / "assets" / path, digest)
            for cell, digest in frozen["pgie"].items():
                artifact(case / "amd" / cell / "pgie.txt", digest)

        def pipeline(case, row, evidence, seconds):
            # ``seconds`` is the planned duration, independent of the result it validates.
            path = case / row["evidence"]
            result = evidence["result"]
            fps = row.get("fps", 0)
            require(not evidence["failures"] and evidence["returncode"] == 0, path, "failed")
            errors = validate_result(result, int(row["cell"].split("_")[0][1:]), seconds, fps)
            require(not errors, path, errors)
            errors = validate_csv(path.with_suffix(".csv"), result, fps)
            require(not errors, path, errors)
            for item in evidence["files"].values():
                artifact(case / item["path"], item["sha256"])
            text = path.with_suffix(".log").read_text()
            graphs = [
                dict(
                    (k, int(v))
                    for k, v in re.findall(r"(captures|replays|fallbacks|disabled)=(\d+)", line)
                )
                for line in text.splitlines()
                if line.startswith("mainstream-migraphx-graph:")
            ]
            require(
                graphs
                and all(
                    g["captures"] == 1
                    and g["replays"] > 0
                    and g["fallbacks"] == 0
                    and g["disabled"] == 0
                    for g in graphs
                ),
                path,
                "graph replay coverage",
            )
            require(
                evidence["compiled_cache"] == evidence["compiled_cache_after"],
                path,
                "compiled cache changed",
            )
            decode = gpu_evidence(text)
            require(not decode["failures"], path, decode["failures"])
            primary = [
                dict(
                    (k, int(v))
                    for k, v in re.findall(r"(batch|calls|samples|failures)=(\d+)", line)
                )
                for line in text.splitlines()
                if line.startswith("mainstream-nvinfer-primary:")
            ]
            require(
                primary
                and all(
                    p["batch"] == effective_batch(row["cell"]) and p["failures"] == 0
                    for p in primary
                ),
                path,
                "primary inference counters",
            )
            executed = sum(p["samples"] for p in primary)
            require(
                executed == sum(p["samples"] for p in decode["counters"]),
                path,
                "GPU decode sample coverage",
            )
            require(executed >= result["measured_frames"], path, "primary sample coverage")
            require(
                result["zero_copy_ratio"] == 1
                and result["device_input_frames"] == result["input_frames"],
                path,
                "device input coverage",
            )
            require(
                result["va_host_bridges"] == 0 and result["va_direct_imports"] > 0,
                path,
                "VA import coverage",
            )
            if "rate" in row:
                require(row["rate"] == result["pipeline_fps"], path, "recorded rate")
            if "api_counters_file" in evidence:
                item = evidence["api_counters_file"]
                artifact(case / item["path"], item["sha256"])
                samples = [
                    json.loads(line) for line in (case / item["path"]).read_text().splitlines()
                ]
                audited = audit_counter_samples(
                    samples, "api", evidence["process_pid"], result, seconds
                )
                require(audited["valid"], path, audited["failures"])

        case = root / "sustained-r1"
        data = load(case / "final-comparison.json")
        require(
            data["complete"]
            and data["sustained"]
            and data["protocol"] == "amd-provider-pipeline-final-v2",
            "incomplete or unexpected sustained protocol",
        )
        expected = execution_plan(CELLS, 300, 3)
        require(data["plan"] == expected, "recorded plan differs from the frozen protocol")
        require(
            len(data["rows"]) == len(expected)
            and [
                {key: row[key] for key in task}
                for row, task in zip(data["rows"], expected, strict=True)
            ]
            == expected,
            "rows differ from the frozen protocol",
        )
        identity(case, data, CONTROLLER)
        runtime_commit(
            args.checkout, record["runtime_commit"], data["identity"]["full_source_closure"]
        )
        for row in data["rows"]:
            require(row["valid"] and not row["failures"], row["evidence"], "invalid row")
            require(row["controls"] == data["performance_controls"], row["evidence"], "controls")
            require(
                all(row["controls"][key] == value for key, value in CONTROLS.items()),
                row["evidence"],
                "frozen controls",
            )
            path = case / row["evidence"]
            artifact(path, row["evidence_sha256"])
            evidence = load(path)
            if row["kind"] in ("provider", "warmup_provider"):
                artifact(path.with_suffix(".log"), evidence["log_sha256"])
                artifact(path.with_suffix(".resources.jsonl"), evidence["resources_sha256"])
                parsed = provider_metrics(
                    path.with_suffix(".log").read_text(), row["batch"], row["seconds"], True
                )
                require(
                    not parsed["failures"] and evidence["returncode"] == 0, path, parsed["failures"]
                )
                require(row["rate"] == parsed["infer_fps"], path, "recorded rate")
            else:
                pipeline(case, row, evidence, row["seconds"])
            checks.append(
                dict(
                    kind=row["kind"],
                    cell=row["cell"],
                    run=row["run"],
                    rate=row["rate"],
                    raw_verified=True,
                )
            )
        require(
            data["summary"] == [summarize(data["rows"], cell) for cell in CELLS],
            "recorded summary differs from the recomputed one",
        )
        derived = derive(root, record["sha256"])
        for name in [name for name in derived if not (output / name).exists()]:
            # Absent until summarize_final.py has run on a freshly audited archive.
            print(f"audit_final: {name} not present; not checked", file=sys.stderr)
            del derived[name]
        changed = differences(output, derived)
        require(not changed, "derived files differ from the archived evidence:", changed)
        for kind in ("resource", "overlap", "finite", "loop"):
            case = root / (kind + "-r1")
            follow = load(case / "followup.json")
            require(follow["complete"] and follow["kind"] == kind, kind, "follow-up incomplete")
            identity(case, follow, FOLLOWUP_CONTROLLER)
            native_case = Path(option_value(follow["command"], "--root"))
            require(native_case.name == case.name, native_case, "is not", case.name)
            seconds = declared_seconds(follow["command"])
            for row in follow["rows"]:
                require(row["valid"] and not row["failures"], row["evidence"], "invalid row")
                path = case / row["evidence"]
                artifact(path, row["evidence_sha256"])
                evidence = load(path)
                if kind == "finite":
                    log = path.with_name(path.name.replace(".audit.json", ".log"))
                    frames = int(
                        follow["clip_transform"]["ffprobe"]["streams"][0]["nb_read_frames"]
                    )
                    checked = validate_receipts(
                        log.read_text(),
                        int(row["cell"].split("_")[0][1:]),
                        frames,
                        effective_batch(row["cell"]),
                        "amd",
                    )
                    require(
                        checked["valid"] and evidence["execution"]["returncode"] == 0,
                        path,
                        checked["failures"],
                    )
                    for native, digest in evidence["execution"]["files_sha256"].items():
                        artifact(root / archived_path(native, native_case.parent), digest)
                else:
                    pipeline(case, row, evidence, seconds)
                checks.append(dict(kind=kind, cell=row["cell"], raw_verified=True))
    audit = dict(
        archive_sha256=record["sha256"],
        every_member_hashed=True,
        checks=checks,
        limitations=[
            "One 300-second offered-load latency cohort per cell; FPS uses three runs.",
            "Finite and looping checks use a separate two-second stream-copy clip.",
            "Failed initial resource collection is retained and excluded.",
            "Resource ranges establish observations, not an all-duration memory guarantee.",
        ],
    )
    (output / "AUDIT.json").write_text(json.dumps(audit, indent=2) + "\n")
    print(json.dumps(audit))


if __name__ == "__main__":
    try:
        main()
    except AuditError as error:
        raise SystemExit(f"audit_final: {error}") from error
