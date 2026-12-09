# NVIDIA deepstream_tao_apps

## Canonical source

- Repository: https://github.com/NVIDIA-AI-IOT/deepstream_tao_apps
- Revision: `b5363fa47b5539e5c768dcf61065426edd1478a9`
- Submodule: `examples/nvidia/deepstream_tao_apps`

```sh
git submodule update --init examples/nvidia/deepstream_tao_apps
```

The application checkout is unmodified. The CMake build compiles its C/C++ app
sources and CPU parsers against Mainstream, including the production `ms_cudart`
compatibility library. It does not compile a per-test CUDA or TensorRT substitute.
The runner never sets `LD_PRELOAD` and does not replace Python process behavior.

## Functional acceptance

The open ONNX/media fixtures and SHA-256 manifest in `tests/fixtures/tao_app_suite`
are reused as pinned inputs. Temporary configurations give every model a fresh
engine path and every app an isolated output directory. The application-specific
oracle is:

| Application | Native output required |
|---|---|
| C `tao_classifier` | Eight raw score tensors matching `[0.05, 0.95]`, yielding `vehicle` |
| C `tao_detection` | Decodable rendered detection video matching its reviewed golden |
| C `tao_segmentation` | Decodable rendered segmentation video matching its reviewed golden |
| C `deepstream-mdx-perception-app` | At least eight valid `other` KITTI detections with finite boxes |
| C `deepstream-nvocdr-app` | **Unsupported:** external nvOCDR model repository and OCR inference service required |
| C `deepstream-pose-classification` | Raw logits matching `[0, 0, 0, 4, 0, 0]`, yielding `standing`; H.265 MP4 output |
| C `deepstream_custom_preprocessing_app` | **Unsupported on AMD:** canonical `roi_conversion.cu` requires nvcc/CUDA; no HIP port exists |
| C `deepstream_lpr_app` | Native `Plate License ABC123` output and at least eight metadata-bearing frames |
| Python `tao_detection` | Rendered detection and instance-mask videos matching their reviewed goldens |
| Python `tao_segmentation` | Decodable rendered semantic-segmentation video matching its reviewed golden |
| Python `deepstream-mdx-perception-app` | Decodable rendered detection video matching its reviewed golden |
| Python `deepstream-nvocdr-app` | **Unsupported:** external nvOCDR model repository and OCR inference service required |
| Python `deepstream-pose-classification` | Raw logits matching `[0, 0, 0, 4, 0, 0]`, yielding `standing` |
| Python `deepstream_lpr_app` | Decodable rendered LPR video matching its reviewed golden |

Goldens are first-frame PNGs reviewed as application output; acceptance decodes
the video, counts at least eight frames, and requires SSIM >= 0.85. Classifier and
pose tests use DeepStream's native `raw-output-file-write` tensors and derive
the class independently from pinned expected values. EOS alone, failed
applications with stale artifacts, missing output, and incorrect model results
fail. Unsupported entries are not registered as skipped tests or counted as passes.

## Commands

On the AMD host:

```sh
sh skills/deepstream-python-apps/scripts/setup-python.sh
.venv/bin/python -m pip install 'cuda-python<13'
.venv/bin/python -m pip install torch --index-url https://download.pytorch.org/whl/cpu
export CPATH="$PWD/src/libs/gstelements/nvinfer:/opt/rocm/include${CPATH:+:$CPATH}"
export LIBRARY_PATH="/opt/rocm/lib${LIBRARY_PATH:+:$LIBRARY_PATH}"
export LD_LIBRARY_PATH="/opt/rocm/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
cmake -B build -S src -DTAO_APPS_CATALOG_ENABLE_AMD=ON \
  -DCMAKE_HIP_COMPILER_ROCM_ROOT=/opt/rocm \
  -DPython3_EXECUTABLE="$PWD/.venv/bin/python"
cmake --build build -j8
ctest --test-dir build --output-on-failure -j1 -R '^tao_apps_catalog_'
```

The hardware tests require ROCm, an AMD GPU as render device 0, FFmpeg/ffprobe,
OpenCV, GStreamer Python bindings, and Mainstream plugins from the same build.
Results come from `just parity`, not from this file.
