# vLLM reference app on AMD

Issue: #763. Canonical sources are `src/apps/reference_apps/deepstream-vllm-plugin`; the acceptance harness audits the app, plugin, and config-loader hashes before running. No NVIDIA source edit or process hook is used.

## Isolated AMD dependencies

The host uses Python 3.14. Create `/home/jonas/Dev/mainstream-vllm-venv` with `python3 -m venv`, then follow AMD's RDNA wheel instructions:

```sh
python -m pip install uv
uv pip install --python /home/jonas/Dev/mainstream-vllm-venv/bin/python \
  --index-url https://repo.amd.com/rocm/whl-multi-arch/ \
  'torch[device-gfx1100]==2.11.0+rocm7.14.1' \
  'torchvision[device-gfx1100]==0.26.0+rocm7.14.1' \
  'torchaudio==2.11.0+rocm7.14.1'
/home/jonas/Dev/mainstream-vllm-venv/bin/python -m pip install \
  https://rocm.frameworks.amd.com/whl-multi-arch/vllm-rdna/flash-attn/flash_attn-2.8.3-py3-none-any.whl
uv pip install --python /home/jonas/Dev/mainstream-vllm-venv/bin/python \
  https://rocm.frameworks.amd.com/whl-multi-arch/vllm-rdna/vllm/vllm-0.23.1.dev1%2Brocm7.14.1.g9ddef7117.d20260831-cp314-cp314-linux_x86_64.whl
/home/jonas/Dev/mainstream-vllm-venv/bin/python -m pip install --upgrade 'tensorizer==2.12.1'
/home/jonas/Dev/mainstream-vllm-venv/bin/uv pip install \
  --python /home/jonas/Dev/mainstream-vllm-venv/bin/python 'transformers==4.57.6'
```

AMD's instructions: https://rocm.docs.amd.com/projects/ai-ecosystem/en/latest/inference/vllm.html

The custom Python element also requires `gst-python`. On the Arch host, extract the matching package without changing the host system:

```sh
mkdir -p /home/jonas/Dev/mainstream-gst-python
curl -fsSL https://archlinux.org/packages/extra/x86_64/gst-python/download/ \
  -o /tmp/gst-python.pkg.tar.zst
bsdtar -xf /tmp/gst-python.pkg.tar.zst -C /home/jonas/Dev/mainstream-gst-python
export GST_PYTHON_SITE=/home/jonas/Dev/mainstream-gst-python/usr/lib/python3.14/site-packages
```

## Acceptance

Use `Qwen/Qwen2.5-VL-3B-Instruct` in image-only mode instead of the documented 40GB+ Cosmos model. The RX 7900 XT has 20GB. The harness generates an eight-frame H.264/MP4 clip and requires actual model output, a `vlm-result` dry-run JSON payload with stream/segment fields, and EOS.

```sh
cmake -B build-rocm -S src \
  -DCMAKE_HIP_COMPILER=/opt/rocm/lib/llvm/bin/clang++ \
  -DCMAKE_HIP_COMPILER_ROCM_ROOT=/opt/rocm \
  -DVLLM_VENV=/home/jonas/Dev/mainstream-vllm-venv
cmake --build build-rocm --target vllm_plugin_run_deps -j2
python3 tests/apps/vllm_plugin/run_stock_app.py \
  --build build-rocm --venv /home/jonas/Dev/mainstream-vllm-venv
```

## Verified result

Three consecutive final runs on the RX 7900 XT passed on 2026-11-15. Each audited all three NVIDIA source hashes, processed eight frames, emitted one valid `vlm-result` dry-run JSON payload containing Qwen's real text result, reached EOS, and shut down the engine without leaving a GPU process. `vllm_buffer_dlpack` also passes with real ROCm Torch, covering wrapped and raw qdata surfaces, GI and host-only Buffer inputs, native buffer retention, tensor ownership release, and unconsumed DLPack capsules.
