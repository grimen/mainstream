#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""AMD/mainstream Inference Builder: generates portable nvinfer/deepstream-app pipelines.

Generates mainstream-compatible nvinfer configs, deepstream-app configs, ROCm launcher
scripts, and model repositories from declarative DeepStream Inference Builder specs,
enforcing the portable key audit contract in src/libs/gstelements/nvinfer/CONFIG-KEY-AUDIT.md.
Standard library only.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shlex
import shutil
import sys
from pathlib import Path
from typing import Any

ALLOWED_BACKENDS = ("deepstream/nvinfer", "deepstream/nvinferserver")
PORTABLE_MODEL_SUFFIXES = (".onnx", ".mxr")

# Exact 11 rejected keys from src/libs/gstelements/nvinfer/CONFIG-KEY-AUDIT.md.
REJECTED_KEYS = frozenset(
    {
        "custom-network-config",
        "dynamic-properties",
        "engine-create-func-name",
        "layer-device-precision",
        "model-file",
        "output-io-formats",
        "proto-file",
        "tlt-encoded-model",
        "tlt-model-key",
        "uff-file",
        "uff-input-order",
    }
)

NUMERIC_RANGES: dict[str, set[int]] = {
    "cluster-mode": {0, 1, 2, 3, 4},
    "process-mode": {1, 2},
    "network-mode": {0, 1, 2},
    "network-type": {0, 1, 2, 3, 100},
    "model-color-format": {0, 1, 2},
    "network-input-order": {0, 1},
}

_ENV_TEMPLATE_RE = re.compile(r"^\$([A-Za-z_][A-Za-z0-9_]*)\|(.*)$")
_SAFE_NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$")


def resolve_env_value(value: Any, env: dict[str, str] | None = None) -> Any:
    """Resolve Inference Builder '$VAR|default' placeholders against env."""
    if not isinstance(value, str):
        return value
    m = _ENV_TEMPLATE_RE.match(value.strip())
    if not m:
        return value
    var_name, default = m.group(1), m.group(2)
    lookup = env if env is not None else os.environ
    raw = lookup.get(var_name, default)
    low = raw.lower()
    if low == "true":
        return True
    if low == "false":
        return False
    try:
        return int(raw)
    except ValueError:
        try:
            return float(raw)
        except ValueError:
            return raw


def _is_portable_model_path(path_str: str) -> bool:
    low = path_str.strip().lower()
    return any(low.endswith(ext) for ext in PORTABLE_MODEL_SUFFIXES)


def _parse_nvinfer_kv(config_text: str) -> dict[str, str]:
    """Extract property-section key/value pairs from INI or simple YAML nvinfer configs."""
    props: dict[str, str] = {}
    section = ""
    for raw_line in config_text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#") or line.startswith(";"):
            continue
        if line.startswith("[") and line.endswith("]"):
            section = line[1:-1].strip().lower()
            continue
        if "=" in line:
            key, val = line.split("=", 1)
            key = key.strip()
            val = val.strip()
            if section in ("", "property"):
                props[key] = val
            continue
        if ":" in line:
            key, val = line.split(":", 1)
            key = key.strip()
            val = val.strip()
            if not val:
                section = key.lower()
            elif section in ("", "property"):
                props[key] = val
    return props


def validate_nvinfer_config(config_text: str) -> dict[str, Any]:
    """Validate an nvinfer config against mainstream's portable CONFIG-KEY-AUDIT contract."""
    props = _parse_nvinfer_kv(config_text)
    errors: list[str] = []
    warnings: list[str] = []

    onnx_file = props.get("onnx-file", "").strip()
    engine_file = props.get("model-engine-file", "").strip()
    has_portable_model = bool(onnx_file and _is_portable_model_path(onnx_file)) or bool(
        engine_file and _is_portable_model_path(engine_file)
    )

    if not has_portable_model:
        if engine_file:
            errors.append(
                f"model-engine-file '{engine_file}' is not a portable ONNX/MXR model and no onnx-file is set"
            )
        else:
            errors.append(
                "Missing portable model: set onnx-file (.onnx) or portable model-engine-file (.onnx/.mxr)"
            )

    for key, val in props.items():
        if key not in REJECTED_KEYS:
            continue
        if key == "layer-device-precision" and val == "":
            warnings.append("Empty layer-device-precision is ignored on portable backend")
            continue
        if key == "tlt-model-key" and has_portable_model:
            warnings.append("tlt-model-key is ignored when paired with a portable ONNX/MXR model")
            continue
        errors.append(
            f"Unsupported TensorRT/proprietary key '{key}' (rejected by CONFIG-KEY-AUDIT)"
        )

    for key, allowed in NUMERIC_RANGES.items():
        if key in props and props[key] != "":
            try:
                num = int(props[key])
            except ValueError:
                errors.append(f"Key '{key}' must be an integer, got '{props[key]}'")
                continue
            if num not in allowed:
                errors.append(f"Key '{key}={num}' outside portable allowed set {sorted(allowed)}")

    return {
        "valid": len(errors) == 0,
        "errors": errors,
        "warnings": warnings,
        "parsed_keys": sorted(props.keys()),
    }


def render_nvinfer_config(
    *,
    onnx_file: str,
    batch_size: int = 1,
    network_mode: int = 2,
    network_type: int = 0,
    num_detected_classes: int = 80,
    labelfile_path: str = "",
    infer_dims: str = "",
    cluster_mode: int = 2,
    pre_cluster_threshold: float = 0.25,
    nms_iou_threshold: float = 0.45,
    net_scale_factor: float = 0.0039215697906911373,
    model_color_format: int = 0,
    gie_unique_id: int = 1,
    custom_lib_path: str = "",
    parse_bbox_func_name: str = "",
) -> str:
    """Render a mainstream/AMD-compatible nvinfer INI configuration file."""
    if not _is_portable_model_path(onnx_file):
        raise ValueError(f"onnx_file must end with .onnx or .mxr for AMD/mainstream: {onnx_file!r}")
    if int(network_mode) not in NUMERIC_RANGES["network-mode"]:
        raise ValueError(
            f"network_mode must be one of 0 (FP32), 1 (INT8), 2 (FP16), got {network_mode}"
        )
    if int(cluster_mode) not in NUMERIC_RANGES["cluster-mode"]:
        raise ValueError(f"cluster_mode must be in 0..4, got {cluster_mode}")
    if int(batch_size) < 1:
        raise ValueError("batch_size must be >= 1")

    lines = [
        "# Generated by mainstream Inference Builder (AMD/portable)",
        "[property]",
        "gpu-id=0",
        f"net-scale-factor={net_scale_factor}",
        f"model-color-format={int(model_color_format)}",
        f"onnx-file={onnx_file}",
        f"batch-size={int(batch_size)}",
        f"network-mode={int(network_mode)}",
        f"network-type={int(network_type)}",
        f"num-detected-classes={int(num_detected_classes)}",
        f"gie-unique-id={int(gie_unique_id)}",
        f"cluster-mode={int(cluster_mode)}",
        "process-mode=1",
    ]
    if labelfile_path:
        lines.append(f"labelfile-path={labelfile_path}")
    if infer_dims:
        lines.append(f"infer-dims={infer_dims}")
    if custom_lib_path:
        lines.append(f"custom-lib-path={custom_lib_path}")
    if parse_bbox_func_name:
        lines.append(f"parse-bbox-func-name={parse_bbox_func_name}")

    lines.extend(
        [
            "",
            "[class-attrs-all]",
            f"pre-cluster-threshold={pre_cluster_threshold}",
            f"nms-iou-threshold={nms_iou_threshold}",
        ]
    )
    return "\n".join(lines) + "\n"


def _render_app_config(
    *,
    nvinfer_config_path: Path,
    batch_size: int,
    batch_timeout: int,
    tracker_cfg: dict[str, Any] | None,
    kitti_dir: str,
    enable_osd: bool,
    enable_display: bool,
) -> str:
    lines = [
        "# Generated by mainstream Inference Builder (AMD/portable)",
        "[application]",
        "enable-perf-measurement=1",
        "perf-measurement-interval-sec=5",
    ]
    if kitti_dir:
        lines.append(f"gie-kitti-output-dir={kitti_dir}")

    lines.extend(
        [
            "",
            "[source0]",
            "enable=1",
            "type=3",
            "uri=file:///workspace/sample.mp4",
            "num-sources=1",
            "gpu-id=0",
            "",
            "[streammux]",
            "gpu-id=0",
            "live-source=0",
            f"batch-size={int(batch_size)}",
            f"batched-push-timeout={int(batch_timeout)}",
            "width=1920",
            "height=1080",
            "",
            "[primary-gie]",
            "enable=1",
            "gpu-id=0",
            "gie-unique-id=1",
            f"batch-size={int(batch_size)}",
            f"config-file={nvinfer_config_path.name}",
        ]
    )
    if tracker_cfg:
        lines.extend(
            [
                "",
                "[tracker]",
                "enable=1",
                f"tracker-width={int(tracker_cfg.get('width', 640))}",
                f"tracker-height={int(tracker_cfg.get('height', 384))}",
                f"ll-lib-file={tracker_cfg.get('ll_lib_file', 'libnvds_nvmultiobjecttracker.so')}",
                f"ll-config-file={tracker_cfg.get('ll_config_file', 'config_tracker_IOU.yml')}",
                "gpu-id=0",
            ]
        )
    lines.extend(
        [
            "",
            "[osd]",
            f"enable={1 if enable_osd else 0}",
            "gpu-id=0",
            "border-width=2",
            "",
            "[sink0]",
            "enable=1",
            f"type={2 if enable_display else 1}",
            "sync=0",
            "source-id=0",
            "gpu-id=0",
        ]
    )
    return "\n".join(lines) + "\n"


def _safe_child_path(base_dir: Path, name: str) -> Path:
    if not _SAFE_NAME_RE.match(name):
        raise ValueError(f"Unsafe model name (must match {_SAFE_NAME_RE.pattern}): {name!r}")
    base_resolved = base_dir.resolve()
    target = (base_resolved / name).resolve()
    try:
        target.relative_to(base_resolved)
    except ValueError as exc:
        raise ValueError(f"Path traversal blocked: {name!r}") from exc
    return target


def prepare_model_repository(
    model_repo: str | Path,
    model_name: str,
    onnx_file: str | Path,
    labels: list[str] | None = None,
    nvinfer_config_text: str | None = None,
) -> dict[str, Any]:
    """Stage an ONNX/MXR model and optional labels/config inside model_repo safely."""
    repo_root = Path(model_repo)
    repo_root.mkdir(parents=True, exist_ok=True)
    model_dir = _safe_child_path(repo_root, model_name)
    src_model = Path(onnx_file)
    if not src_model.is_file():
        raise FileNotFoundError(f"Model file not found: {src_model}")
    if not _is_portable_model_path(src_model.name):
        raise ValueError(f"Only portable ONNX/MXR models are allowed: {src_model.name}")

    model_dir.mkdir(parents=True, exist_ok=True)
    dst_onnx = model_dir / src_model.name
    if src_model.resolve() != dst_onnx.resolve():
        shutil.copy2(src_model, dst_onnx)

    labels_path: Path | None = None
    if labels is not None:
        labels_path = model_dir / "labels.txt"
        labels_path.write_text("\n".join(labels) + "\n", encoding="utf-8")

    cfg_path: Path | None = None
    if nvinfer_config_text is not None:
        audit = validate_nvinfer_config(nvinfer_config_text)
        if not audit["valid"]:
            raise ValueError(f"Invalid nvinfer config: {audit['errors']}")
        cfg_path = model_dir / "nvdsinfer_config.txt"
        cfg_path.write_text(nvinfer_config_text, encoding="utf-8")

    return {
        "model_name": model_name,
        "model_dir": str(model_dir),
        "onnx_path": str(dst_onnx),
        "labels_path": str(labels_path) if labels_path else None,
        "config_path": str(cfg_path) if cfg_path else None,
    }


def build_pipeline(
    spec: dict[str, Any],
    output_dir: str | Path,
    env: dict[str, str] | None = None,
) -> dict[str, Any]:
    """Generate a complete AMD/mainstream pipeline bundle from an Inference Builder spec."""
    name = spec.get("name")
    if not isinstance(name, str) or not name.strip():
        raise ValueError("Spec requires a non-empty 'name'")
    models = spec.get("models")
    if not isinstance(models, list) or not models:
        raise ValueError("Spec requires a non-empty 'models' list")

    primary = models[0]
    backend = primary.get("backend", "deepstream/nvinfer")
    if backend not in ALLOWED_BACKENDS:
        raise ValueError(f"Unsupported backend {backend!r}; expected one of {ALLOWED_BACKENDS}")

    params = primary.get("parameters") or {}
    batch_size = int(resolve_env_value(primary.get("max_batch_size", 1), env))
    onnx_file = str(resolve_env_value(params.get("onnx_file", ""), env))
    if not onnx_file:
        raise ValueError("Primary model parameters must specify 'onnx_file'")

    nvinfer_text = render_nvinfer_config(
        onnx_file=onnx_file,
        batch_size=batch_size,
        network_mode=int(resolve_env_value(params.get("network_mode", 2), env)),
        network_type=int(resolve_env_value(params.get("network_type", 0), env)),
        num_detected_classes=int(resolve_env_value(params.get("num_detected_classes", 80), env)),
        labelfile_path=str(resolve_env_value(params.get("labelfile_path", ""), env)),
        infer_dims=str(resolve_env_value(params.get("infer_dims", ""), env)),
        cluster_mode=int(resolve_env_value(params.get("cluster_mode", 2), env)),
        pre_cluster_threshold=float(
            resolve_env_value(params.get("pre_cluster_threshold", 0.25), env)
        ),
        nms_iou_threshold=float(resolve_env_value(params.get("nms_iou_threshold", 0.45), env)),
        custom_lib_path=str(resolve_env_value(params.get("custom_lib_path", ""), env)),
        parse_bbox_func_name=str(resolve_env_value(params.get("parse_bbox_func_name", ""), env)),
    )
    audit = validate_nvinfer_config(nvinfer_text)
    if not audit["valid"]:
        raise ValueError(f"Generated config failed validation: {audit['errors']}")

    out_path = Path(output_dir)
    out_path.mkdir(parents=True, exist_ok=True)
    nvinfer_cfg_path = out_path / "nvdsinfer_config.txt"
    nvinfer_cfg_path.write_text(nvinfer_text, encoding="utf-8")

    render_cfg = params.get("render_config") or {}
    enable_display = bool(resolve_env_value(render_cfg.get("enable_display", False), env))
    enable_osd = bool(resolve_env_value(render_cfg.get("enable_osd", True), env))
    kitti_cfg = params.get("kitti_output_path") or {}
    kitti_infer = str(resolve_env_value(kitti_cfg.get("infer", ""), env))

    app_cfg_text = _render_app_config(
        nvinfer_config_path=nvinfer_cfg_path,
        batch_size=batch_size,
        batch_timeout=int(resolve_env_value(params.get("batch_timeout", 33333), env)),
        tracker_cfg=params.get("tracker_config"),
        kitti_dir=kitti_infer,
        enable_osd=enable_osd,
        enable_display=enable_display,
    )
    app_cfg_path = out_path / "deepstream_app_config.txt"
    app_cfg_path.write_text(app_cfg_text, encoding="utf-8")

    launcher_path = out_path / "run_amd.sh"
    launcher_text = (
        "\n".join(
            [
                "#!/bin/sh",
                "# Generated by mainstream Inference Builder (AMD ROCm / portable)",
                "set -eu",
                'BUILD_DIR="${MAINSTREAM_BUILD_DIR:-/work/build}"',
                'export GST_PLUGIN_PATH="${BUILD_DIR}/gst-plugins${GST_PLUGIN_PATH:+:$GST_PLUGIN_PATH}"',
                'export MAINSTREAM_MXR_CACHE="${MAINSTREAM_MXR_CACHE:-${HOME}/.cache/mainstream/mxr}"',
                'mkdir -p "${MAINSTREAM_MXR_CACHE}"',
                f'exec "${{BUILD_DIR}}/deepstream-app" -c {shlex.quote(str(app_cfg_path))}',
            ]
        )
        + "\n"
    )
    launcher_path.write_text(launcher_text, encoding="utf-8")
    launcher_path.chmod(0o755)

    rocm_docker_cmd = (
        "docker run --rm --device /dev/kfd --device /dev/dri "
        "--group-add video --group-add render "
        f"-v {shlex.quote(str(out_path))}:/workspace/pipeline "
        "mainstream-rocm:local /workspace/pipeline/run_amd.sh"
    )

    result = {
        "name": name,
        "backend": backend,
        "batch_size": batch_size,
        "nvinfer_config": str(nvinfer_cfg_path),
        "app_config": str(app_cfg_path),
        "launcher_script": str(launcher_path),
        "rocm_docker_cmd": rocm_docker_cmd,
        "validation": audit,
    }
    (out_path / "manifest.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def _load_spec(path: Path) -> dict[str, Any]:
    text = path.read_text(encoding="utf-8")
    if path.suffix.lower() in (".yaml", ".yml"):
        try:
            import yaml  # type: ignore[import-untyped]
        except ImportError as exc:
            raise RuntimeError("Install PyYAML to load .yaml specs, or pass a .json spec") from exc
        data = yaml.safe_load(text)
    else:
        data = json.loads(text)
    if not isinstance(data, dict):
        raise ValueError("Spec top-level must be a mapping/object")
    return data


def _cmd_build(args: argparse.Namespace) -> int:
    spec = _load_spec(Path(args.spec))
    result = build_pipeline(spec, args.output)
    print(json.dumps(result, indent=2))
    return 0


def _cmd_validate_config(args: argparse.Namespace) -> int:
    text = Path(args.config).read_text(encoding="utf-8")
    audit = validate_nvinfer_config(text)
    print(json.dumps(audit, indent=2))
    return 0 if audit["valid"] else 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="AMD/mainstream Inference Builder CLI (portable ONNX/MIGraphX pipelines)."
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_build = sub.add_parser("build", help="Generate nvinfer + deepstream-app bundle from spec")
    p_build.add_argument("--spec", required=True, help="Pipeline spec JSON/YAML")
    p_build.add_argument("--output", required=True, help="Output directory for generated pipeline")
    p_build.set_defaults(func=_cmd_build)

    p_val = sub.add_parser(
        "validate-config", help="Validate nvinfer config against AMD/portable contract"
    )
    p_val.add_argument("--config", required=True, help="nvinfer config file")
    p_val.set_defaults(func=_cmd_validate_config)

    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    sys.exit(main())
