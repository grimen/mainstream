# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Contract tests for the AMD/mainstream Inference Builder MCP stdio server.

Derived from DeepStream 9.1 Inference Builder MCP server contract (DS_AI_Agent_MCP.html)
and Model Context Protocol JSON-RPC 2.0 stdio transport semantics.
"""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
MCP_CLI = REPO_ROOT / "tools" / "inference_builder_amd" / "mcp_server.py"


def _rpc_session(messages: list[dict], extra_args: list[str] | None = None) -> list[dict]:
    cmd = [sys.executable, str(MCP_CLI), *(extra_args or [])]
    payload = "\n".join(json.dumps(m) for m in messages) + "\n"
    proc = subprocess.run(
        cmd, input=payload, capture_output=True, text=True, check=False, timeout=30
    )
    if proc.returncode != 0:
        raise AssertionError(f"MCP server exited {proc.returncode}: {proc.stderr}")
    responses = []
    for line in proc.stdout.splitlines():
        line = line.strip()
        if line:
            responses.append(json.loads(line))
    return responses


class TestInferenceBuilderMCPAMD(unittest.TestCase):
    def test_initialize_list_tools_and_resources(self) -> None:
        responses = _rpc_session(
            [
                {
                    "jsonrpc": "2.0",
                    "id": 1,
                    "method": "initialize",
                    "params": {
                        "protocolVersion": "2024-11-05",
                        "clientInfo": {"name": "test-client", "version": "1.0"},
                        "capabilities": {},
                    },
                },
                {"jsonrpc": "2.0", "method": "notifications/initialized"},
                {"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}},
                {"jsonrpc": "2.0", "id": 3, "method": "resources/list", "params": {}},
                {"jsonrpc": "2.0", "id": 4, "method": "ping", "params": {}},
            ]
        )
        self.assertEqual(len(responses), 4)
        init_res = responses[0]["result"]
        self.assertEqual(init_res["serverInfo"]["name"], "mainstream-inference-builder-amd")
        self.assertIn("tools", init_res["capabilities"])

        tool_names = {t["name"] for t in responses[1]["result"]["tools"]}
        expected = {
            "generate_nvinfer_config",
            "generate_inference_pipeline",
            "validate_nvinfer_config",
            "prepare_model_repository",
            "get_system_info",
            "read_model_file",
        }
        self.assertTrue(expected.issubset(tool_names), f"missing {expected - tool_names}")

        resource_uris = {r["uri"] for r in responses[2]["result"]["resources"]}
        self.assertIn("docs://amd-platform-guide.md", resource_uris)
        self.assertIn("schema://mainstream-amd-config.json", resource_uris)
        self.assertEqual(responses[3]["result"], {})

    def test_tool_calls_generate_validate_system_info_and_traversal_guard(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            model_root = tmp_path / "models"
            model_root.mkdir()
            onnx = model_root / "detector.onnx"
            onnx.write_bytes(b"ONNX_DUMMY")
            (model_root / "labels.txt").write_text("person\nbicycle\n", encoding="utf-8")
            secret = tmp_path / "outside_secret.txt"
            secret.write_text("TOP_SECRET", encoding="utf-8")
            out_dir = tmp_path / "generated"

            responses = _rpc_session(
                [
                    {
                        "jsonrpc": "2.0",
                        "id": 10,
                        "method": "tools/call",
                        "params": {"name": "get_system_info", "arguments": {}},
                    },
                    {
                        "jsonrpc": "2.0",
                        "id": 11,
                        "method": "tools/call",
                        "params": {
                            "name": "generate_nvinfer_config",
                            "arguments": {
                                "onnx_file": str(onnx),
                                "batch_size": 4,
                                "network_mode": 2,
                                "num_detected_classes": 2,
                                "pre_cluster_threshold": 0.3,
                            },
                        },
                    },
                    {
                        "jsonrpc": "2.0",
                        "id": 12,
                        "method": "tools/call",
                        "params": {
                            "name": "generate_inference_pipeline",
                            "arguments": {
                                "spec": {
                                    "name": "mcp-detect",
                                    "model_repo": str(model_root),
                                    "models": [
                                        {
                                            "name": "det",
                                            "backend": "deepstream/nvinfer",
                                            "max_batch_size": 2,
                                            "parameters": {
                                                "onnx_file": str(onnx),
                                                "network_mode": 0,
                                                "num_detected_classes": 2,
                                            },
                                        }
                                    ],
                                },
                                "output_dir": str(out_dir),
                            },
                        },
                    },
                    {
                        "jsonrpc": "2.0",
                        "id": 13,
                        "method": "tools/call",
                        "params": {
                            "name": "read_model_file",
                            "arguments": {"relative_path": "labels.txt"},
                        },
                    },
                    {
                        "jsonrpc": "2.0",
                        "id": 14,
                        "method": "tools/call",
                        "params": {
                            "name": "read_model_file",
                            "arguments": {"relative_path": "../outside_secret.txt"},
                        },
                    },
                ],
                extra_args=["--model-root", str(model_root), "--workspace-root", str(tmp_path)],
            )

            by_id = {r["id"]: r for r in responses}
            sys_info = json.loads(by_id[10]["result"]["content"][0]["text"])
            self.assertFalse(by_id[10]["result"].get("isError", False))
            self.assertIn("platform", sys_info)
            self.assertIn("rocm_devices", sys_info)

            cfg_payload = json.loads(by_id[11]["result"]["content"][0]["text"])
            self.assertFalse(by_id[11]["result"].get("isError", False))
            self.assertIn("onnx-file=", cfg_payload["config_text"])
            self.assertTrue(cfg_payload["validation"]["valid"])

            pipe_payload = json.loads(by_id[12]["result"]["content"][0]["text"])
            self.assertFalse(by_id[12]["result"].get("isError", False))
            self.assertTrue(Path(pipe_payload["nvinfer_config"]).exists())
            self.assertIn("/dev/kfd", pipe_payload["rocm_docker_cmd"])

            read_ok = by_id[13]["result"]
            self.assertFalse(read_ok.get("isError", False))
            self.assertIn("person", read_ok["content"][0]["text"])

            # Path traversal outside model_root must fail cleanly with isError=True.
            read_bad = by_id[14]["result"]
            self.assertTrue(read_bad.get("isError", False))
            self.assertNotIn("TOP_SECRET", read_bad["content"][0]["text"])

    def test_unknown_method_returns_jsonrpc_error(self) -> None:
        responses = _rpc_session(
            [{"jsonrpc": "2.0", "id": 99, "method": "no/such/method", "params": {}}]
        )
        self.assertEqual(len(responses), 1)
        self.assertEqual(responses[0]["error"]["code"], -32601)


if __name__ == "__main__":
    unittest.main()
