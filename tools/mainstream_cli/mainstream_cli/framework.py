# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import re
from dataclasses import dataclass
from pathlib import Path

from .util import CliError

TARGET_DEEPSTREAM_VERSION = (9, 1)
TEXT_SUFFIXES = {".txt", ".yml", ".yaml", ".py", ".sh", ".toml", ".cfg", ".json", ".h", ".md"}


@dataclass(frozen=True)
class Detection:
    framework: str
    configs: list[Path]
    entrypoint: Path | None
    deepstream_version: str | None
    savant_version: str | None
    confidence: str
    evidence: list[str]


def _version_tuple(value: str) -> tuple[int, int]:
    match = re.fullmatch(r"(\d+)\.(\d+)(?:\.\d+)?", value)
    if not match:
        raise CliError(f"DeepStream version must be MAJOR.MINOR, got {value!r}", 2)
    return int(match.group(1)), int(match.group(2))


def _text_files(project: Path):
    names = {"dockerfile", "requirements.txt", "requirements-dev.txt", "pyproject.toml", "setup.py"}
    for path in sorted(project.rglob("*")):
        if not path.is_file():
            continue
        relative = path.relative_to(project)
        if any(
            part.startswith(".") or part in ("build", "node_modules", "models")
            for part in relative.parts
        ):
            continue
        if path.suffix.lower() in TEXT_SUFFIXES or path.name.lower() in names:
            yield path


def _read(path: Path) -> str:
    try:
        return path.read_text(errors="replace")
    except OSError:
        return ""


def _savant_schema(text: str) -> bool:
    return bool(
        re.search(r"^pipeline:\s*$", text, re.M)
        and re.search(r"^  (?:elements|source):", text, re.M)
        and re.search(r"^name:\s*\S+", text, re.M)
    )


def _deepstream_schema(path: Path, text: str) -> bool:
    if path.suffix == ".txt":
        return bool(re.search(r"^\[(?:application|source\d*|streammux|sink\d*)]", text, re.M))
    return bool(re.search(r"^(?:source|streammux|sink\d*|application):", text, re.M))


def _version_evidence(files: list[tuple[Path, str]]) -> tuple[str | None, list[str]]:
    versions: dict[str, list[str]] = {}
    for path, text in files:
        found = []
        major = re.search(r"NVDS_VERSION_MAJOR\s+(\d+)", text)
        minor = re.search(r"NVDS_VERSION_MINOR\s+(\d+)", text)
        if major and minor:
            found.append(f"{major.group(1)}.{minor.group(1)}")
        found.extend(re.findall(r"nvcr\.io/nvidia/deepstream[^:\s]*:(\d+\.\d+)(?:[.-]|$)", text))
        found.extend(re.findall(r"DeepStreamSDK\s+(\d+\.\d+)", text))
        found.extend(re.findall(r"(?i:deepstream_version)[\s:=]+[\"']?(\d+\.\d+)", text))
        for version in found:
            versions.setdefault(version, []).append(str(path))
    if len(versions) == 1:
        version = next(iter(versions))
        return version, [f"DeepStream {version} reported by {path}" for path in versions[version]]
    if len(versions) > 1:
        return None, ["Conflicting DeepStream versions: " + ", ".join(sorted(versions))]
    return None, []


def _savant_version(files: list[tuple[Path, str]]) -> tuple[str | None, list[str]]:
    for path, text in files:
        match = re.search(
            r"(?:savant|savant_version)\s*(?:==|=|>=|~>)\s*[\"']?(\d+\.\d+(?:\.\d+)?)", text, re.I
        )
        if match:
            return match.group(1), [f"Savant version reported by {path}"]
    return None, []


def detect_project(
    project: Path,
    *,
    framework: str | None = None,
    ds_version: str | None = None,
    config: str | None = None,
) -> Detection:
    if framework and framework not in ("deepstream", "savant"):
        raise CliError(f"Unknown framework {framework!r}; expected deepstream or savant", 2)
    files = [(path, _read(path)) for path in _text_files(project)]
    savant_configs = [
        path for path, text in files if path.suffix in (".yml", ".yaml") and _savant_schema(text)
    ]
    deepstream_configs = [
        path
        for path, text in files
        if path.suffix in (".txt", ".yml", ".yaml") and _deepstream_schema(path, text)
    ]
    if config:
        selected = Path(config).expanduser()
        if not selected.is_absolute():
            selected = project / selected
        selected = selected.resolve()
        if not selected.is_file():
            raise CliError(f"Config not found: {selected}")
        text = _read(selected)
        if framework == "savant" or (not framework and _savant_schema(text)):
            savant_configs = [selected]
            deepstream_configs = []
        else:
            deepstream_configs = [selected]
            if not framework:
                savant_configs = []
    savant_python = [
        path
        for path, text in files
        if re.search(r"(?:import\s+savant|from\s+savant|savant\.entrypoint)", text)
    ]
    deepstream_python = [
        path
        for path, text in files
        if re.search(r"(?:import\s+pyds|from\s+pyds|deepstream-app)", text)
    ]
    if framework == "savant":
        detected_framework = "savant"
    elif framework == "deepstream":
        detected_framework = "deepstream"
    elif savant_configs and deepstream_configs:
        detected_framework = "mixed"
    elif savant_configs or (savant_python and not deepstream_configs):
        detected_framework = "savant"
    elif deepstream_configs or deepstream_python:
        detected_framework = "deepstream"
    elif savant_python:
        detected_framework = "savant"
    else:
        detected_framework = "unknown"
    configs = savant_configs if detected_framework == "savant" else deepstream_configs
    python_entrypoints = savant_python + deepstream_python
    if not python_entrypoints:
        python_entrypoints = [
            path for path, _ in files if path.suffix in (".py", ".sh", ".c", ".cpp")
        ]
    entrypoint = (
        configs[0]
        if len(configs) == 1
        else python_entrypoints[0]
        if not configs and python_entrypoints
        else None
    )
    version, version_evidence = _version_evidence(files)
    savant_version, savant_evidence = _savant_version(files)
    evidence = []
    evidence.extend(f"Savant pipeline schema: {path}" for path in savant_configs)
    evidence.extend(f"DeepStream config schema: {path}" for path in deepstream_configs)
    evidence.extend(f"Savant Python entry point: {path}" for path in savant_python)
    evidence.extend(version_evidence)
    evidence.extend(savant_evidence)
    if ds_version:
        version = f"{_version_tuple(ds_version)[0]}.{_version_tuple(ds_version)[1]}"
        evidence.append(f"DeepStream {version} asserted by user override")
    if framework:
        evidence.append(f"Framework asserted by user override: {framework}")
    confidence = (
        "high"
        if configs and detected_framework != "mixed"
        else "medium"
        if detected_framework != "unknown"
        else "low"
    )
    if detected_framework == "mixed":
        confidence = "low"
    return Detection(
        detected_framework,
        configs,
        entrypoint,
        version,
        savant_version,
        confidence,
        evidence,
    )


def compatibility(detection: Detection) -> str:
    if detection.framework == "mixed":
        return "unverified"
    if not detection.deepstream_version:
        return "unverified"
    version = _version_tuple(detection.deepstream_version)
    if version < TARGET_DEEPSTREAM_VERSION:
        return "unsupported"
    if version > TARGET_DEEPSTREAM_VERSION:
        return "unverified"
    return "supported"


def compatibility_allowed(detection: Detection, allow_unverified: bool = False) -> bool:
    status = compatibility(detection)
    return status == "supported" or (status == "unverified" and allow_unverified)
