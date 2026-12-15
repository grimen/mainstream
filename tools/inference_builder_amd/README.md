# Mainstream AMD Inference Builder & MCP Server

Portable, zero-dependency DeepStream Inference Builder and Model Context Protocol
(MCP) stdio server targeting AMD ROCm / MIGraphX / VA-API pipelines.

## Components

- `builder.py`: generates portable `nvinfer` configs (`.onnx`/`.mxr`, validated
  against `src/libs/gstelements/nvinfer/CONFIG-KEY-AUDIT.md`), `deepstream-app`
  configs (including tracker and `gie-kitti-output-dir`), `run_amd.sh` launchers,
  and ROCm `docker run --device /dev/kfd --device /dev/dri` commands.
- `mcp_server.py`: standard JSON-RPC 2.0 MCP stdio server exposing:
  - `generate_nvinfer_config`
  - `generate_inference_pipeline`
  - `validate_nvinfer_config`
  - `prepare_model_repository`
  - `get_system_info`
  - `read_model_file` (scoped to `--model-root` with path-traversal protection)
  - Resources: `schema://mainstream-amd-config.json`, `docs://amd-platform-guide.md`

## Usage

```sh
python3 tools/inference_builder_amd/builder.py build --spec spec.json --output ./bundle
python3 tools/inference_builder_amd/builder.py validate-config --config ./bundle/nvdsinfer_config.txt
python3 tools/inference_builder_amd/mcp_server.py --model-root ./models --workspace-root ./work
```
