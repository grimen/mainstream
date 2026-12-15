#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Zero-dependency MCP (Model Context Protocol) JSON-RPC 2.0 stdio server for AMD/mainstream.

Exposes DeepStream Inference Builder tooling (`generate_nvinfer_config`,
`generate_inference_pipeline`, `validate_nvinfer_config`, `prepare_model_repository`,
`get_system_info`, `read_model_file`) and AMD platform/schema resources to MCP-compatible
coding agents over stdio without requiring external pip packages.
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import shutil
import sys
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parent))
import builder  # noqa: E402

PROTOCOL_VERSION = "2024-11-05"
SERVER_INFO = {"name": "mainstream-inference-builder-amd", "version": "1.0.0"}

AMD_PLATFORM_GUIDE = """# Mainstream AMD ROCm Platform Guide

- Runtime: mainstream portable DeepStream-compatible GStreamer plugins (`nvinfer` via MIGraphX,
  `nvv4l2decoder`/`nvv4l2h264enc` via VA-API DMABUF, HIP surface kernels).
- Models: ONNX (`.onnx`) or compiled MIGraphX plans (`.mxr`). Proprietary TensorRT `.engine`,
  `.etlt`, and `.uff` files are rejected.
- Precision: `network-mode=0` (FP32), `network-mode=1` (INT8), `network-mode=2` (FP16).
  `network-mode=3` (BEST) is rejected.
- Container GPU access: `--device /dev/kfd --device /dev/dri --group-add video --group-add render`.
- Environment: set `GST_PLUGIN_PATH=<build>/gst-plugins` and `MAINSTREAM_MXR_CACHE`.
"""

CONFIG_SCHEMA_JSON = json.dumps(
    {
        "$schema": "http://json-schema.org/draft-07/schema#",
        "title": "Mainstream AMD Inference Builder Spec",
        "type": "object",
        "required": ["name", "models"],
        "properties": {
            "name": {"type": "string"},
            "model_repo": {"type": "string"},
            "models": {
                "type": "array",
                "minItems": 1,
                "items": {
                    "type": "object",
                    "required": ["name", "backend", "parameters"],
                    "properties": {
                        "name": {"type": "string"},
                        "backend": {"enum": list(builder.ALLOWED_BACKENDS)},
                        "max_batch_size": {"type": ["integer", "string"]},
                        "parameters": {
                            "type": "object",
                            "required": ["onnx_file"],
                            "properties": {
                                "onnx_file": {"type": "string"},
                                "network_mode": {"enum": [0, 1, 2]},
                                "cluster_mode": {"enum": [0, 1, 2, 3, 4]},
                                "num_detected_classes": {"type": "integer", "minimum": 1},
                            },
                        },
                    },
                },
            },
        },
    },
    indent=2,
)

TOOLS = [
    {
        "name": "generate_nvinfer_config",
        "description": "Generate and validate a portable AMD/mainstream nvinfer INI config.",
        "inputSchema": {
            "type": "object",
            "required": ["onnx_file"],
            "properties": {
                "onnx_file": {"type": "string"},
                "batch_size": {"type": "integer", "default": 1},
                "network_mode": {"type": "integer", "enum": [0, 1, 2], "default": 2},
                "network_type": {"type": "integer", "default": 0},
                "num_detected_classes": {"type": "integer", "default": 80},
                "labelfile_path": {"type": "string", "default": ""},
                "infer_dims": {"type": "string", "default": ""},
                "cluster_mode": {"type": "integer", "enum": [0, 1, 2, 3, 4], "default": 2},
                "pre_cluster_threshold": {"type": "number", "default": 0.25},
                "nms_iou_threshold": {"type": "number", "default": 0.45},
            },
        },
    },
    {
        "name": "generate_inference_pipeline",
        "description": "Build a complete AMD/mainstream pipeline bundle (nvinfer, deepstream-app, ROCm launcher).",
        "inputSchema": {
            "type": "object",
            "required": ["spec", "output_dir"],
            "properties": {
                "spec": {"type": "object"},
                "output_dir": {"type": "string"},
            },
        },
    },
    {
        "name": "validate_nvinfer_config",
        "description": "Audit an nvinfer config against mainstream's portable CONFIG-KEY-AUDIT contract.",
        "inputSchema": {
            "type": "object",
            "required": ["config_text"],
            "properties": {"config_text": {"type": "string"}},
        },
    },
    {
        "name": "prepare_model_repository",
        "description": "Safely stage an ONNX/MXR model and labels into the model repository.",
        "inputSchema": {
            "type": "object",
            "required": ["model_name", "onnx_file"],
            "properties": {
                "model_name": {"type": "string"},
                "onnx_file": {"type": "string"},
                "labels": {"type": "array", "items": {"type": "string"}},
            },
        },
    },
    {
        "name": "get_system_info",
        "description": "Report host architecture, AMD ROCm/KFD/DRI devices, and available tooling.",
        "inputSchema": {"type": "object", "properties": {}},
    },
    {
        "name": "read_model_file",
        "description": "Read a text file inside the configured model repository (path-traversal protected).",
        "inputSchema": {
            "type": "object",
            "required": ["relative_path"],
            "properties": {"relative_path": {"type": "string"}},
        },
    },
]

RESOURCES = [
    {
        "uri": "schema://mainstream-amd-config.json",
        "name": "Mainstream AMD Config Schema",
        "description": "JSON Schema for mainstream AMD Inference Builder pipeline specs.",
        "mimeType": "application/json",
    },
    {
        "uri": "docs://amd-platform-guide.md",
        "name": "AMD ROCm Platform Guide",
        "description": "Hardware, precision, ONNX/MXR, and ROCm container guidance for mainstream.",
        "mimeType": "text/markdown",
    },
]


class MainstreamMCPServer:
    """Stateless JSON-RPC 2.0 handler implementing the MCP stdio protocol."""

    def __init__(self, model_root: Path | None = None, workspace_root: Path | None = None) -> None:
        self.model_root = (model_root or Path.cwd()).resolve()
        self.workspace_root = (workspace_root or Path.cwd()).resolve()

    def _safe_under(self, root: Path, raw_path: str) -> Path:
        p = Path(raw_path)
        resolved = p.resolve() if p.is_absolute() else (root / p).resolve()
        try:
            resolved.relative_to(root)
        except ValueError as exc:
            raise ValueError(f"Access denied outside root '{root}': {raw_path!r}") from exc
        return resolved

    def _get_system_info(self) -> dict[str, Any]:
        dri_nodes = (
            sorted(str(p) for p in Path("/dev/dri").glob("renderD*"))
            if Path("/dev/dri").exists()
            else []
        )
        return {
            "platform": platform.system(),
            "arch": platform.machine(),
            "python": platform.python_version(),
            "rocm_devices": {
                "kfd": Path("/dev/kfd").exists(),
                "render_nodes": dri_nodes,
            },
            "tools": {
                "rocminfo": shutil.which("rocminfo") is not None,
                "gst_inspect": shutil.which("gst-inspect-1.0") is not None,
                "migraphx_driver": shutil.which("migraphx-driver") is not None,
            },
            "model_root": str(self.model_root),
            "workspace_root": str(self.workspace_root),
        }

    def _call_tool(self, name: str, args: dict[str, Any]) -> dict[str, Any]:
        try:
            if name == "generate_nvinfer_config":
                cfg_text = builder.render_nvinfer_config(
                    onnx_file=str(args["onnx_file"]),
                    batch_size=int(args.get("batch_size", 1)),
                    network_mode=int(args.get("network_mode", 2)),
                    network_type=int(args.get("network_type", 0)),
                    num_detected_classes=int(args.get("num_detected_classes", 80)),
                    labelfile_path=str(args.get("labelfile_path", "")),
                    infer_dims=str(args.get("infer_dims", "")),
                    cluster_mode=int(args.get("cluster_mode", 2)),
                    pre_cluster_threshold=float(args.get("pre_cluster_threshold", 0.25)),
                    nms_iou_threshold=float(args.get("nms_iou_threshold", 0.45)),
                )
                payload = {
                    "config_text": cfg_text,
                    "validation": builder.validate_nvinfer_config(cfg_text),
                }
                text = json.dumps(payload, indent=2)
            elif name == "generate_inference_pipeline":
                out_dir = self._safe_under(self.workspace_root, str(args["output_dir"]))
                payload = builder.build_pipeline(args["spec"], out_dir)
                text = json.dumps(payload, indent=2)
            elif name == "validate_nvinfer_config":
                payload = builder.validate_nvinfer_config(str(args["config_text"]))
                text = json.dumps(payload, indent=2)
            elif name == "prepare_model_repository":
                payload = builder.prepare_model_repository(
                    model_repo=self.model_root,
                    model_name=str(args["model_name"]),
                    onnx_file=str(args["onnx_file"]),
                    labels=args.get("labels"),
                )
                text = json.dumps(payload, indent=2)
            elif name == "get_system_info":
                text = json.dumps(self._get_system_info(), indent=2)
            elif name == "read_model_file":
                target = self._safe_under(self.model_root, str(args["relative_path"]))
                if not target.is_file():
                    raise FileNotFoundError(f"Model file not found: {args['relative_path']}")
                text = target.read_text(encoding="utf-8")
            else:
                raise KeyError(f"Unknown tool: {name}")
            return {"content": [{"type": "text", "text": text}], "isError": False}
        except Exception as exc:
            return {"content": [{"type": "text", "text": f"Error: {exc}"}], "isError": True}

    def handle_request(self, req: dict[str, Any]) -> dict[str, Any] | None:
        method = req.get("method")
        req_id = req.get("id")
        params = req.get("params") or {}

        # Notifications have no id and require no response.
        if req_id is None:
            return None

        if method == "initialize":
            result: Any = {
                "protocolVersion": PROTOCOL_VERSION,
                "serverInfo": SERVER_INFO,
                "capabilities": {"tools": {}, "resources": {}},
            }
        elif method == "ping":
            result = {}
        elif method == "tools/list":
            result = {"tools": TOOLS}
        elif method == "tools/call":
            result = self._call_tool(str(params.get("name", "")), params.get("arguments") or {})
        elif method == "resources/list":
            result = {"resources": RESOURCES}
        elif method == "resources/read":
            uri = params.get("uri")
            if uri == "schema://mainstream-amd-config.json":
                result = {
                    "contents": [
                        {"uri": uri, "mimeType": "application/json", "text": CONFIG_SCHEMA_JSON}
                    ]
                }
            elif uri == "docs://amd-platform-guide.md":
                result = {
                    "contents": [
                        {"uri": uri, "mimeType": "text/markdown", "text": AMD_PLATFORM_GUIDE}
                    ]
                }
            else:
                return {
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "error": {"code": -32602, "message": f"Unknown resource URI: {uri}"},
                }
        else:
            return {
                "jsonrpc": "2.0",
                "id": req_id,
                "error": {"code": -32601, "message": f"Method not found: {method}"},
            }

        return {"jsonrpc": "2.0", "id": req_id, "result": result}


def serve_stdio(server: MainstreamMCPServer) -> int:
    """Serve newline-delimited JSON-RPC 2.0 MCP messages on stdin/stdout."""
    for raw_line in sys.stdin:
        line = raw_line.strip()
        if not line:
            continue
        try:
            req = json.loads(line)
        except json.JSONDecodeError as exc:
            err = {
                "jsonrpc": "2.0",
                "id": None,
                "error": {"code": -32700, "message": f"Parse error: {exc}"},
            }
            sys.stdout.write(json.dumps(err) + "\n")
            sys.stdout.flush()
            continue

        resp = server.handle_request(req)
        if resp is not None:
            sys.stdout.write(json.dumps(resp) + "\n")
            sys.stdout.flush()
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Mainstream AMD Inference Builder MCP JSON-RPC 2.0 stdio server."
    )
    parser.add_argument(
        "--model-root",
        default=os.environ.get("MAINSTREAM_MODEL_ROOT", str(Path.cwd())),
        help="Root directory for model files (read_model_file / prepare_model_repository)",
    )
    parser.add_argument(
        "--workspace-root",
        default=os.environ.get("MAINSTREAM_WORKSPACE_ROOT", str(Path.cwd())),
        help="Root directory for generated inference pipelines",
    )
    args = parser.parse_args(argv)
    server = MainstreamMCPServer(
        model_root=Path(args.model_root),
        workspace_root=Path(args.workspace_root),
    )
    return serve_stdio(server)


if __name__ == "__main__":
    sys.exit(main())
