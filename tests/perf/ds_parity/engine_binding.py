#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Bind a TensorRT engine to the ONNX bytes it was built from.

A serialized engine does not carry its source model, and loading it never
consults the ONNX. The only available tie is the build itself: the build log
names the model and the engine it saved, and a record written straight after
the build holds the digests of the model, the engine and that log. A series
that refers to this record in its manifest is "bound"; one without it is
"unbound", and any disagreement is a "mismatch".
"""

import argparse
import json
from pathlib import Path

from environment import sha256

BUILD_LOG = "engine-build.log"
BUILD_RECORD = "engine-build.json"


def parse_build_log(text):
    """Return the model and engine named by a successful trtexec build."""
    passed = [line for line in text.splitlines() if line.startswith("&&&& PASSED TensorRT.trtexec")]
    parsed = {"passed": len(passed) == 1, "model": None, "engine": None}
    if not parsed["passed"]:
        return parsed
    arguments = passed[0].partition("#")[2].split()
    for key, option in (("model", "--onnx="), ("engine", "--saveEngine=")):
        values = [word[len(option) :] for word in arguments if word.startswith(option)]
        if len(values) == 1 and values[0]:
            parsed[key] = values[0]
    return parsed


def log_failures(text, cell, model):
    parsed = parse_build_log(text)
    failures = []
    if not parsed["passed"]:
        failures.append("engine_build_not_passed")
    if not parsed["model"] or Path(parsed["model"]).name != model:
        failures.append("engine_build_names_other_model")
    if not parsed["engine"] or tuple(Path(parsed["engine"]).parts[-3:]) != (
        "nvidia",
        cell,
        "model.engine",
    ):
        failures.append("engine_build_names_other_engine")
    return failures


def audit(root, cell, model, model_sha256, engine_sha256, recorded=None):
    """Classify one cell's engine as bound, unbound or mismatched.

    `engine_sha256` is the digest the measured runs observed and `recorded` is
    the binding stored in the series manifest when the runs started.
    """
    directory = Path(root) / "nvidia" / cell
    record_path, log_path = directory / BUILD_RECORD, directory / BUILD_LOG
    result = {"status": "unbound", "failures": [], "record_sha256": sha256(record_path)}
    recorded = recorded if isinstance(recorded, dict) else {}
    if not record_path.is_file():
        result["failures"].append("engine_build_record_missing")
        if recorded.get("record_sha256"):
            result["status"] = "mismatch"
        if log_path.is_file():
            # Without digests a build log cannot bind anything; say what it names.
            result["unhashed_build_log_names_model"] = not log_failures(
                log_path.read_text(errors="replace"), cell, model
            )
        return result
    try:
        record = json.loads(record_path.read_text())
    except (OSError, ValueError):
        record = {}
    if not isinstance(record, dict):
        record = {}
    failures = result["failures"]
    if not record.get("build_log_sha256") or sha256(log_path) != record.get("build_log_sha256"):
        failures.append("engine_build_log_digest")
    failures.extend(
        log_failures(
            log_path.read_text(errors="replace") if log_path.is_file() else "", cell, model
        )
    )
    if record.get("cell") != cell or record.get("model") != model:
        failures.append("engine_build_record_identity")
    if not model_sha256 or record.get("model_sha256") != model_sha256:
        failures.append("engine_built_from_other_model_bytes")
    if not engine_sha256 or record.get("engine_sha256") != engine_sha256:
        failures.append("engine_differs_from_build")
    if recorded.get("record_sha256") and recorded["record_sha256"] != result["record_sha256"]:
        failures.append("engine_build_record_changed")
    if failures:
        result["status"] = "mismatch"
    elif not recorded.get("record_sha256"):
        failures.append("engine_build_record_not_in_manifest")
    else:
        result["status"] = "bound"
    return result


def combine(statuses):
    statuses = list(statuses)
    if "mismatch" in statuses:
        return "mismatch"
    return "bound" if statuses and all(status == "bound" for status in statuses) else "unbound"


def require(root, model, model_sha256, cells):
    """Refuse to start a new series unless every cell's engine is bound."""
    bindings = {}
    for cell in cells:
        directory = Path(root) / "nvidia" / cell
        binding = audit(
            root,
            cell,
            model,
            model_sha256,
            sha256(directory / "model.engine"),
            {"record_sha256": sha256(directory / BUILD_RECORD)},
        )
        if binding["status"] != "bound":
            raise SystemExit(
                f"{cell}: TensorRT engine is not bound to {model}: {binding['failures']}; "
                "build it with nvidia_engine.sh"
            )
        bindings[cell] = binding
    return bindings


def write_record(root, cell, model, model_sha256_before):
    root = Path(root)
    directory = root / "nvidia" / cell
    log_path = directory / BUILD_LOG
    model_sha256 = sha256(root / "assets" / model)
    engine_sha256 = sha256(directory / "model.engine")
    failures = log_failures(
        log_path.read_text(errors="replace") if log_path.is_file() else "", cell, model
    )
    if not model_sha256 or model_sha256 != model_sha256_before:
        failures.append("model_changed_during_build")
    if not engine_sha256:
        failures.append("engine_missing")
    if failures:
        raise SystemExit(f"{cell}: engine build cannot be recorded: {failures}")
    record = {
        "schema": 1,
        "cell": cell,
        "model": model,
        "model_sha256": model_sha256,
        "engine_sha256": engine_sha256,
        "build_log": BUILD_LOG,
        "build_log_sha256": sha256(log_path),
    }
    path = directory / BUILD_RECORD
    path.write_text(json.dumps(record, indent=2) + "\n")
    return path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--cell", required=True)
    parser.add_argument("--model", required=True)
    parser.add_argument("--model-sha256-before", required=True)
    args = parser.parse_args()
    print(write_record(args.root.resolve(), args.cell, args.model, args.model_sha256_before))


if __name__ == "__main__":
    main()
