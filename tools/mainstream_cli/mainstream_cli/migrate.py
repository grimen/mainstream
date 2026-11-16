# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import configparser
import re
from pathlib import Path

from .framework import Detection, compatibility, compatibility_allowed, detect_project
from .util import CliError, atomic_write

NVIDIA_PREFIX = "/opt/nvidia/deepstream/deepstream"
PATH_KEYS = {
    "config-file",
    "config-file-path",
    "onnx-file",
    "model-engine-file",
    "labelfile-path",
    "custom-lib-path",
    "ll-lib-file",
    "ll-config-file",
    "msg-broker-proto-lib",
    "uri",
    "location",
}


def finding(
    kind: str,
    status: str,
    message: str,
    path: Path,
    remedy: str,
    key: str | None = None,
) -> dict[str, str]:
    value = {
        "kind": kind,
        "status": status,
        "message": message,
        "file": str(path),
        "remedy": remedy,
    }
    if key:
        value["key"] = key
    return value


def discover_configs(project: Path, explicit: str | None = None) -> list[Path]:
    if explicit:
        config = Path(explicit).expanduser()
        if not config.is_absolute():
            config = project / config
        if not config.is_file():
            raise CliError(f"Config not found: {config}")
        return [config.resolve()]
    candidates = []
    for path in sorted(project.rglob("*")):
        if not path.is_file() or any(
            part.startswith(".") for part in path.relative_to(project).parts
        ):
            continue
        if path.suffix not in (".txt", ".yml", ".yaml"):
            continue
        try:
            text = path.read_text()
        except UnicodeDecodeError:
            continue
        if path.suffix == ".txt" and re.search(
            r"^\[(?:application|source\d*|streammux|sink\d*)]", text, re.M
        ):
            candidates.append(path)
        elif path.suffix in (".yml", ".yaml") and re.search(
            r"^(?:source|streammux|sink\d*|application):", text, re.M
        ):
            candidates.append(path)
    primary = [
        path
        for path in candidates
        if "pgie" not in path.name.lower() and "infer" not in path.name.lower()
    ]
    return primary or candidates


def _parser(path: Path) -> configparser.ConfigParser:
    parser = configparser.ConfigParser(interpolation=None, strict=False)
    parser.optionxform = str
    try:
        parser.read(path)
    except configparser.Error as exc:
        raise CliError(f"Cannot parse {path}: {exc}") from exc
    return parser


def _resolve_reference(config: Path, value: str) -> Path | None:
    if value.startswith(("rtsp://", "http://", "https://")):
        return None
    path_text = value[7:] if value.startswith("file://") else value
    if not path_text or "<" in path_text:
        return None
    path = Path(path_text).expanduser()
    return path if path.is_absolute() else config.parent / path


def _analyze_yaml(path: Path, sample_root: Path | None) -> list[dict[str, str]]:
    text = path.read_text()
    results = [
        finding(
            "yaml-manual",
            "supported",
            "YAML is runnable and diagnosable but automatic YAML rewrites are disabled.",
            path,
            "Run with `mainstream run --config "
            + str(path)
            + "`; edit any required changes manually.",
        )
    ]
    groups: dict[str, dict[str, str]] = {}
    group = None
    for line in text.splitlines():
        top = re.match(r"^([A-Za-z][A-Za-z0-9_-]*):", line)
        if top:
            group = top.group(1)
            groups.setdefault(group, {})
            continue
        item = re.match(r"^\s+([A-Za-z0-9_-]+)\s*:\s*([^#]+?)\s*$", line)
        if group and item:
            groups[group][item.group(1)] = item.group(2).strip().strip("\"'")
    for group, values in groups.items():
        if values.get("enable", "1").lower() in ("0", "false"):
            continue
        if re.fullmatch(r"source\d*", group) and values.get("type") not in (None, "2", "3", "4"):
            results.append(
                finding(
                    "unsupported-source",
                    "manual",
                    f"[{group}] type={values['type']} is not supported; URI types 2/3 and RTSP type 4 are supported.",
                    path,
                    "Convert the input to a URI/RTSP source or keep it on the NVIDIA runtime.",
                    "type",
                )
            )
        if re.fullmatch(r"sink\d*", group) and values.get("type") not in (None, "1", "2", "3", "6"):
            results.append(
                finding(
                    "unsupported-sink",
                    "manual",
                    f"[{group}] type={values['type']} is not supported; file/fake/EGL/message sinks are available.",
                    path,
                    "Select sink type 1, 2, 3, or 6, or keep this output on the NVIDIA runtime.",
                    "type",
                )
            )
        for key, value in values.items():
            if key == "msg-broker-proto-lib" or (
                key.endswith("lib-path") and NVIDIA_PREFIX in value
            ):
                results.append(
                    finding(
                        "closed-library",
                        "manual",
                        f"{key} references an NVIDIA protocol/custom library: {value}",
                        path,
                        "Use a Mainstream broker adapter or rebuild the custom library against open headers.",
                        key,
                    )
                )
            if key == "model-engine-file" and value.endswith(".engine") and "onnx-file" not in text:
                results.append(
                    finding(
                        "tensorrt-engine",
                        "manual",
                        f"TensorRT engine has no ONNX alternative: {value}",
                        path,
                        "Supply the original ONNX model; Mainstream compiles it with MIGraphX.",
                        key,
                    )
                )
    if NVIDIA_PREFIX in text:
        results.append(
            finding(
                "nvidia-prefix",
                "manual",
                f"YAML contains the NVIDIA installation prefix {NVIDIA_PREFIX}.",
                path,
                f"Replace paths manually with {sample_root or 'your Mainstream sample root'}.",
            )
        )
    return results


def analyze_config(path: Path, sample_root: Path | None = None) -> list[dict[str, str]]:
    if path.suffix.lower() in (".yml", ".yaml"):
        return _analyze_yaml(path, sample_root)
    parser = _parser(path)
    results = [
        finding(
            "config-found",
            "supported",
            "DeepStream INI config discovered.",
            path,
            "Review the remaining findings.",
        )
    ]
    for section in parser.sections():
        values = parser[section]
        if re.fullmatch(r"source\d*", section) and values.get("enable", "1") not in (
            "0",
            "false",
            "False",
        ):
            source_type = values.get("type", "0")
            if source_type not in ("2", "3", "4"):
                results.append(
                    finding(
                        "unsupported-source",
                        "manual",
                        f"[{section}] type={source_type} is not supported; URI types 2/3 and RTSP type 4 are supported.",
                        path,
                        "Convert the input to a URI/RTSP source or keep it on the NVIDIA runtime.",
                        "type",
                    )
                )
        if re.fullmatch(r"sink\d*", section) and values.get("enable", "1") not in (
            "0",
            "false",
            "False",
        ):
            sink_type = values.get("type", "0")
            if sink_type not in ("1", "2", "3", "6"):
                results.append(
                    finding(
                        "unsupported-sink",
                        "manual",
                        f"[{section}] type={sink_type} is not supported; file/fake/EGL/message sinks are available.",
                        path,
                        "Select sink type 1, 2, 3, or 6, or keep this output on the NVIDIA runtime.",
                        "type",
                    )
                )
        for key, value in values.items():
            if key in ("msg-broker-proto-lib",) or (
                key.endswith("lib-path") and NVIDIA_PREFIX in value and value.endswith(".so")
            ):
                results.append(
                    finding(
                        "closed-library",
                        "manual",
                        f"{key} references an NVIDIA protocol/custom library: {value}",
                        path,
                        "Use a Mainstream broker adapter or rebuild the custom library against open headers.",
                        key,
                    )
                )
            if key == "model-engine-file" and value.endswith(".engine"):
                pgie_values = list(values)
                config_ref = values.get("config-file-path") or values.get("config-file")
                has_onnx = any("onnx-file" in item for item in pgie_values)
                if config_ref:
                    referenced = _resolve_reference(path, config_ref)
                    if (
                        referenced
                        and referenced.is_file()
                        and "onnx-file" in referenced.read_text()
                    ):
                        has_onnx = True
                if not has_onnx:
                    results.append(
                        finding(
                            "tensorrt-engine",
                            "manual",
                            f"TensorRT engine has no ONNX alternative: {value}",
                            path,
                            "Supply the original ONNX model; Mainstream compiles it with MIGraphX instead of loading TensorRT engines.",
                            key,
                        )
                    )
            if key in PATH_KEYS and value:
                reference = _resolve_reference(path, value)
                if reference is None:
                    continue
                if NVIDIA_PREFIX in value:
                    replacement = (
                        str(sample_root) + value.split(NVIDIA_PREFIX, 1)[1] if sample_root else None
                    )
                    exists = replacement is not None and Path(replacement).exists()
                    results.append(
                        finding(
                            "nvidia-prefix",
                            "safe-rewrite" if sample_root else "manual",
                            f"{key} uses the NVIDIA installation prefix: {value}",
                            path,
                            f"Use --sample-root DIR to rewrite it to {replacement or 'a portable Mainstream path'}"
                            + (
                                " (target exists)."
                                if exists
                                else "; verify the referenced file exists."
                            ),
                            key,
                        )
                    )
                    if sample_root and not exists:
                        results.append(
                            finding(
                                "missing-asset",
                                "missing",
                                f"Rewritten reference does not exist: {replacement}",
                                path,
                                "Copy the asset to the sample root or correct --sample-root.",
                                key,
                            )
                        )
                elif not reference.exists() and key not in (
                    "model-engine-file",
                    "ll-lib-file",
                    "ll-config-file",
                ):
                    results.append(
                        finding(
                            "missing-asset",
                            "missing",
                            f"Referenced file does not exist: {reference}",
                            path,
                            "Restore the file or update the config path.",
                            key,
                        )
                    )
        config_ref = values.get("config-file-path") or values.get("config-file")
        if config_ref:
            referenced = _resolve_reference(path, config_ref)
            if sample_root and NVIDIA_PREFIX in config_ref:
                referenced = Path(str(sample_root) + config_ref.split(NVIDIA_PREFIX, 1)[1])
            if referenced and referenced.is_file() and referenced != path:
                results.extend(analyze_config(referenced, sample_root))
    return results


def _rewrite_ini(path: Path, sample_root: Path | None) -> bool:
    original = path.read_text()
    lines = []
    for line in original.splitlines(keepends=True):
        if re.match(r"^(\s*)config-file\s*=", line):
            line = re.sub(r"^(\s*)config-file\s*=", r"\1config-file-path=", line, count=1)
        if sample_root:
            line = line.replace(NVIDIA_PREFIX, str(sample_root))
        lines.append(line)
    rewritten = "".join(lines)
    if rewritten == original:
        return False
    backup = path.with_name(path.name + ".mainstream.bak")
    if backup.exists():
        raise CliError(f"Refusing to overwrite existing migration backup: {backup}")
    atomic_write(backup, original)
    atomic_write(path, rewritten)
    return True


def _savant_findings(detection: Detection) -> list[dict[str, str]]:
    results = []
    for path in detection.configs:
        text = path.read_text()
        formats = re.findall(r"^\s+format:\s*([A-Za-z0-9_-]+)", text, re.M)
        for model_format in formats:
            if model_format.lower() != "onnx":
                results.append(
                    finding(
                        "savant-model-format",
                        "manual",
                        f"Savant model format {model_format!r} is not the portable ONNX path.",
                        path,
                        "Supply an ONNX model and set model.format: onnx; do not use a TensorRT engine.",
                        "format",
                    )
                )
    results.append(
        finding(
            "savant-execution",
            "manual",
            "Savant pipeline detected; unchanged-app execution needs a Savant environment and application-specific validation.",
            detection.entrypoint or detection.configs[0],
            "Install Savant and its GStreamer pieces, put Mainstream first on GST_PLUGIN_PATH, then run `python -m savant.entrypoint "
            + str(detection.entrypoint or detection.configs[0])
            + "`. See README.md#run-savant-pipelines.",
        )
    )
    return results


def _write_manifest(project: Path, detection: Detection, status: str) -> None:
    manifest = project / "mainstream.toml"
    if manifest.exists() or not detection.configs:
        return
    config = detection.configs[0]
    relative = config.relative_to(project) if config.is_relative_to(project) else config
    framework = detection.framework
    template = "savant" if framework == "savant" else "external"
    content = (
        f'[project]\nname = "{project.name}"\ntemplate = "{template}"\n'
        f'framework = "{framework}"\nconfig = "{relative}"\n\n'
        f'[source]\ndeepstream_version = "{detection.deepstream_version or "unknown"}"\n'
        f'compatibility = "{status}"\n'
    )
    if detection.savant_version:
        content += f'savant_version = "{detection.savant_version}"\n'
    atomic_write(manifest, content)


def migrate_project(
    project: Path,
    *,
    config: str | None = None,
    apply: bool = False,
    sample_root: str | None = None,
    framework: str | None = None,
    ds_version: str | None = None,
    allow_unverified: bool = False,
) -> tuple[dict[str, object], int]:
    project = project.expanduser().resolve()
    if not project.is_dir():
        raise CliError(f"Project directory not found: {project}")
    sample = Path(sample_root).expanduser().resolve() if sample_root else None
    detection = detect_project(project, framework=framework, ds_version=ds_version, config=config)
    status = compatibility(detection)
    findings = [
        finding(
            "framework",
            "supported" if detection.framework in ("deepstream", "savant") else "manual",
            f"Detected {detection.framework} project with {detection.confidence} confidence.",
            project,
            "Select the intended application with --framework and --config."
            if detection.framework in ("mixed", "unknown")
            else "Review the compatibility findings.",
        ),
        finding(
            "deepstream-version",
            status,
            f"DeepStream source version: {detection.deepstream_version or 'unknown'}; target: 9.1.",
            project,
            "Provide --ds-version 9.1 when there is positive evidence, or use --allow-unverified for an experimental run. Older versions require an application upgrade."
            if status != "unsupported"
            else "Upgrade the application to the DeepStream 9.1 API before running it on Mainstream.",
        ),
    ]
    if allow_unverified and status == "unverified":
        findings.append(
            finding(
                "unverified-allowed",
                "unverified",
                "Execution is allowed by user override but remains unverified.",
                project,
                "Validate application-specific output before treating the project as compatible.",
            )
        )
    allowed = compatibility_allowed(detection, allow_unverified) and detection.framework != "mixed"
    if detection.framework == "savant" and detection.configs:
        findings.extend(_savant_findings(detection))
    else:
        for path in detection.configs:
            findings.extend(analyze_config(path, sample))
    if not detection.configs:
        entrypoint = detection.entrypoint
        if entrypoint is None:
            raise CliError(
                f"No DeepStream/Savant config or application entry point found under {project}."
            )
        findings.append(
            finding(
                "entrypoint-manual",
                "manual",
                f"Application entry point requires manual migration: {entrypoint}",
                entrypoint,
                "Select a DeepStream/Savant config with --config, or port the application explicitly.",
            )
        )
    changed = []
    if apply and allowed:
        if detection.framework != "savant":
            for path in detection.configs:
                if path.suffix == ".txt" and _rewrite_ini(path, sample):
                    changed.append(str(path))
        _write_manifest(project, detection, status)
    blocked = not allowed or any(
        item["status"] in ("manual", "missing", "unsupported") for item in findings
    )
    report = {
        "schema": "mainstream.migration.v1",
        "project": str(project),
        "framework": detection.framework,
        "deepstream_version": detection.deepstream_version,
        "savant_version": detection.savant_version,
        "confidence": detection.confidence,
        "evidence": detection.evidence,
        "compatibility": status,
        "configs": [str(path) for path in detection.configs],
        "findings": findings,
        "applied": apply and allowed,
        "changed": changed,
        "blocked": blocked,
    }
    return report, 3 if blocked else 0
