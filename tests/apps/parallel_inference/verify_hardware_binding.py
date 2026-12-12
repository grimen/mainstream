#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 mainstream contributors
# SPDX-License-Identifier: Apache-2.0

"""Fail-closed binding between an parallel inference contract and the shipped app graph."""

from __future__ import annotations

import csv
import hashlib
import pathlib
import re
import subprocess
import sys

# First mainline commit carrying the protected trees below. The earlier base
# (e20c5fd9) only exists on side branches, so no main checkout descended from it.
EXPECTED_BASE = "0b636fc276d1f9aaf13fe7cecb6fecc7221013c7"
SAMPLE = pathlib.Path("src/apps/reference_apps/deepstream_parallel_inference_app")
PROTECTED_TREES = {
    SAMPLE / "tritonclient/sample/apps": (
        "8b8e124b9f1be5524dcd377235ee670698422eab",
        "c34b82928185cfaa8e793dc48794558106dc497438ecd96d826e6fb9dee909d1",
    ),
    SAMPLE / "tritonclient/sample/configs": (
        "50bb9e4cae340cb2ed9c8d5769173252f3296139",
        "bddbd4a0318922df51e9ef58e0859dadf4146df2e572cca2c7dd1dcea65a6c27",
    ),
}
EXPECTED_CONFIGS = {
    "tritonclient": SAMPLE
    / "tritonclient/sample/configs/apps/bodypose_yolo/source4_1080p_dec_parallel_infer.yml",
    "tritonserver": SAMPLE
    / "tritonclient/sample/configs/apps/vehicle_lpr_analytic/source4_1080p_dec_parallel_infer.yml",
}


def fail(message: str) -> "NoReturn":
    raise SystemExit(f"hardware binding rejected: {message}")


def digest(path: pathlib.Path) -> str:
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def git(repo: pathlib.Path, *args: str) -> str:
    completed = subprocess.run(
        ["git", "-C", str(repo), *args],
        check=True,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    return completed.stdout.strip()


def resolve(root: pathlib.Path, value: str, base: pathlib.Path | None = None) -> pathlib.Path:
    candidate = pathlib.Path(value)
    if not candidate.is_absolute():
        candidate = (base if base is not None else root) / candidate
    try:
        return candidate.resolve(strict=True)
    except FileNotFoundError:
        fail(f"referenced file is absent: {value}")


def reference(root: pathlib.Path, value: str, base: pathlib.Path | None = None) -> pathlib.Path:
    candidate = pathlib.Path(value)
    if not candidate.is_absolute():
        candidate = (base if base is not None else root) / candidate
    return candidate.resolve(strict=False)


def parse_contract(path: pathlib.Path) -> dict[str, list[list[str]]]:
    rows: dict[str, list[list[str]]] = {}
    with path.open(newline="", encoding="utf-8") as stream:
        for fields in csv.reader(stream, delimiter="\t"):
            if (
                not fields
                or not fields[0]
                or fields[0].startswith("#")
                or fields[0] == "PARALLEL_INFERENCE_CONTRACT_V1"
            ):
                continue
            rows.setdefault(fields[0], []).append(fields[1:])
    if rows.get("mode") != [["hardware"]]:
        fail("contract mode must be exactly hardware")
    if len(rows.get("variant", [])) != 1 or rows["variant"][0][0] not in {
        "tritonclient",
        "tritonserver",
    }:
        fail("contract has no single supported variant")
    return rows


def parse_yaml_sections(path: pathlib.Path) -> dict[str, dict[str, str]]:
    sections: dict[str, dict[str, str]] = {}
    current: str | None = None
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].rstrip()
        top = re.fullmatch(r"([^\s:][^:]*):", line)
        if top:
            current = top.group(1)
            sections[current] = {}
            continue
        item = re.fullmatch(r"\s+([^:]+):\s*(.*?)\s*", line)
        if current is not None and item and item.group(2):
            sections[current][item.group(1).strip()] = item.group(2).strip().strip('"')
    return sections


def parse_properties(path: pathlib.Path) -> dict[str, str]:
    values: dict[str, str] = {}
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if "=" in line:
            key, value = line.split("=", 1)
            values[key.strip()] = value.strip().strip('"')
    return values


def one_match(pattern: str, text: str, context: str) -> str:
    matches = re.findall(pattern, text, flags=re.MULTILINE)
    if len(matches) != 1:
        fail(f"expected one {context}, observed {len(matches)}")
    return matches[0]


def triton_model(
    infer_config: pathlib.Path, asset_root: pathlib.Path
) -> tuple[str, pathlib.Path, pathlib.Path]:
    text = infer_config.read_text(encoding="utf-8")
    model_name = one_match(r'^\s*model_name:\s*"([^\"]+)"', text, "model_name")
    repo_value = one_match(r'^\s*root:\s*"([^\"]+)"', text, "model repository root")
    model_repo = resolve(asset_root, repo_value, infer_config.parent)
    model_config = resolve(asset_root, str(pathlib.Path(model_name) / "config.pbtxt"), model_repo)
    default_file = one_match(
        r'^\s*default_model_filename:\s*"([^\"]+)"',
        model_config.read_text(encoding="utf-8"),
        "default_model_filename",
    )
    model = reference(asset_root, str(pathlib.Path(model_name) / "1" / default_file), model_repo)
    return model_name, model, model_config


def checked_contract_files(
    rows: dict[str, list[list[str]]], kind: str, root: pathlib.Path
) -> dict[object, list[str]]:
    result: dict[object, list[str]] = {}
    for fields in rows.get(kind, []):
        expected_fields = 2 if kind == "config" else (8 if kind == "model" else 5)
        if len(fields) != expected_fields:
            fail(f"malformed {kind} row")
        path_index = 0 if kind == "config" else (2 if kind == "model" else 1)
        hash_index = path_index + 1
        raw = fields[path_index]
        if "tests/fixtures/parallel_inference" in raw or "synthetic" in raw.lower():
            fail(f"fixture/synthetic {kind} is forbidden in hardware mode: {raw}")
        path = resolve(root, raw)
        expected = fields[hash_index]
        if not re.fullmatch(r"[0-9a-fA-F]{64}", expected):
            fail(f"invalid SHA-256 for {kind}: {raw}")
        if digest(path) != expected.lower():
            fail(f"SHA-256 mismatch for {kind}: {raw}")
        key: object = (path, fields[0]) if kind == "model" else path
        if key in result:
            fail(f"duplicate {kind} path: {raw}")
        result[key] = fields
    return result


def verify_source_snapshot(repo: pathlib.Path) -> None:
    try:
        if git(repo, "merge-base", "HEAD", EXPECTED_BASE) != EXPECTED_BASE:
            fail(f"HEAD is not descended from expected integration base {EXPECTED_BASE}")
        for relative, (expected_tree, expected_sha256) in PROTECTED_TREES.items():
            actual_tree = git(repo, "rev-parse", f"{EXPECTED_BASE}:{relative.as_posix()}")
            if actual_tree != expected_tree:
                fail(f"expected-base tree identity changed for {relative}")
            changed = subprocess.run(
                ["git", "-C", str(repo), "diff", "--quiet", EXPECTED_BASE, "--", str(relative)]
            )
            if changed.returncode != 0:
                fail(f"tracked shipped source/config differs from {EXPECTED_BASE}: {relative}")
            untracked = git(repo, "ls-files", "--others", "--exclude-standard", "--", str(relative))
            if untracked:
                fail(
                    f"untracked file exists in protected shipped tree: {untracked.splitlines()[0]}"
                )
            aggregate = hashlib.sha256()
            tracked = git(repo, "ls-files", "--", str(relative)).splitlines()
            for name in tracked:
                aggregate.update(name.encode("utf-8"))
                aggregate.update(b"\0")
                aggregate.update(bytes.fromhex(digest(repo / name)))
            if aggregate.hexdigest() != expected_sha256:
                fail(f"SHA-256 dependency snapshot differs for {relative}")
    except subprocess.CalledProcessError as error:
        fail(f"cannot verify expected integration snapshot: {error.stderr.strip()}")


def main() -> int:
    if len(sys.argv) != 5:
        print(
            "usage: verify_hardware_binding.py CONTRACT ASSET_ROOT CONFIG REPO_ROOT",
            file=sys.stderr,
        )
        return 2
    contract_path = pathlib.Path(sys.argv[1]).resolve(strict=True)
    asset_root = pathlib.Path(sys.argv[2]).resolve(strict=True)
    app_config = pathlib.Path(sys.argv[3]).resolve(strict=True)
    repo = pathlib.Path(sys.argv[4]).resolve(strict=True)
    rows = parse_contract(contract_path)
    verify_source_snapshot(repo)
    variant = rows["variant"][0][0]
    sample_root = (repo / SAMPLE).resolve(strict=True)
    if sample_root not in app_config.parents:
        fail("selected app config is outside the shipped sample")
    if app_config != (repo / EXPECTED_CONFIGS[variant]).resolve(strict=True):
        fail(f"selected app config is not the packet's exact {variant} config")

    configs = checked_contract_files(rows, "config", asset_root)
    models = checked_contract_files(rows, "model", asset_root)
    inputs = checked_contract_files(rows, "input", asset_root)
    if app_config not in configs:
        fail("selected app config is not an exact contract config")

    sections = parse_yaml_sections(app_config)
    expected_configs = {app_config}
    expected_models: dict[int, tuple[str, pathlib.Path]] = {}
    generated_models: list[pathlib.Path] = []
    for section, values in sections.items():
        if not section.startswith("primary-gie") or values.get("enable") != "1":
            continue
        try:
            component = int(values["gie-unique-id"])
            infer_config = resolve(asset_root, values["config-file"], app_config.parent)
        except (KeyError, ValueError):
            fail(f"enabled {section} lacks exact component/config binding")
        expected_configs.add(infer_config)
        if variant == "tritonclient":
            properties = parse_properties(infer_config)
            if "onnx-file" not in properties:
                fail(f"client infer config has no onnx-file: {infer_config}")
            model = reference(asset_root, properties["onnx-file"], infer_config.parent)
            if "model-engine-file" not in properties:
                fail(f"client infer config has no model-engine-file: {infer_config}")
            engine = reference(asset_root, properties["model-engine-file"], infer_config.parent)
            if engine.exists():
                fail(f"configured client engine preexists and could bypass pinned ONNX: {engine}")
            generated_models.append(engine)
            expected_models[component] = (infer_config.parent.name, model)
        else:
            model_name, model, model_config = triton_model(infer_config, asset_root)
            expected_configs.add(model_config)
            expected_models[component] = (model_name, model)

    for section, values in sections.items():
        if values.get("enable") != "1" or "cfg-file-path" not in values:
            continue
        nested_config = resolve(asset_root, values["cfg-file-path"], app_config.parent)
        expected_configs.add(nested_config)
        if not section.startswith("secondary-gie"):
            continue
        for nested_section, nested_values in parse_yaml_sections(nested_config).items():
            if not nested_section.startswith("secondary-gie") or nested_values.get("enable") != "1":
                continue
            try:
                component = int(nested_values["gie-unique-id"])
                infer_config = resolve(
                    asset_root, nested_values["config-file"], nested_config.parent
                )
            except (KeyError, ValueError):
                fail(f"enabled nested {nested_section} lacks exact component/config binding")
            expected_configs.add(infer_config)
            model_name, model, model_config = triton_model(infer_config, asset_root)
            expected_configs.add(model_config)
            expected_models[component] = (model_name, model)

    for section_name in ("meta-mux", "source"):
        values = sections.get(section_name, {})
        key = "config-file" if section_name == "meta-mux" else "csv-file-path"
        if key not in values:
            fail(f"app config lacks active {section_name} {key}")
        expected_configs.add(resolve(asset_root, values[key], app_config.parent))

    if set(configs) != expected_configs:
        missing = expected_configs - set(configs)
        extra = set(configs) - expected_configs
        fail(
            f"contract config set does not equal transitive app config set; missing={sorted(map(str, missing))}, extra={sorted(map(str, extra))}"
        )

    observed_models: dict[int, tuple[str, pathlib.Path]] = {}
    for key, fields in models.items():
        path = key[0]
        try:
            component = int(fields[0])
        except ValueError:
            fail("model component id is not an integer")
        if component in observed_models:
            fail(f"duplicate model component id: {component}")
        observed_models[component] = (fields[1], path)
    if observed_models != expected_models:
        fail(
            f"contract models do not equal transitive loaded models; expected={expected_models}, observed={observed_models}"
        )

    source_csv = next(path for path in expected_configs if path.name.endswith(".csv"))
    with source_csv.open(newline="", encoding="utf-8") as stream:
        source_rows = [row for row in csv.DictReader(stream) if row.get("enable") == "1"]
    expected_inputs = set()
    for row in source_rows:
        uri = row.get("uri", "")
        if not uri.startswith("file://"):
            fail(f"hardware acceptance requires pinned file input, observed URI: {uri}")
        expected_inputs.add(resolve(asset_root, uri.removeprefix("file://")))
    if set(inputs) != expected_inputs:
        fail(
            f"contract input set does not equal enabled source CSV inputs; expected={sorted(map(str, expected_inputs))}, observed={sorted(map(str, inputs))}"
        )

    print(
        f"PASS: exact {rows['variant'][0][0]} app graph binds {len(configs)} configs, {len(models)} models, and {len(inputs)} inputs"
    )
    print(f"EXPECTED_BASE\t{EXPECTED_BASE}")
    for relative, (tree, sha256) in PROTECTED_TREES.items():
        print(f"SOURCE_TREE\t{relative}\t{tree}")
        print(f"SOURCE_SHA256\t{relative}\t{sha256}")
    for path in generated_models:
        print(f"GENERATED_MODEL\t{path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
