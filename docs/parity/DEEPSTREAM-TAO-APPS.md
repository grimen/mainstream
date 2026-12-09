# NVIDIA deepstream_tao_apps conformance

Issues: #909 and #875–#888, under example-conformance epic #803.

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

| Issue | Application | Native output required |
|---|---|---|
| #875 | C `tao_classifier` | Eight raw score tensors matching `[0.05, 0.95]`, yielding `vehicle` |
| #876 | C `tao_detection` | Decodable rendered detection video matching its reviewed golden |
| #877 | C `tao_segmentation` | Decodable rendered segmentation video matching its reviewed golden |
| #878 | C `deepstream-mdx-perception-app` | At least eight valid `other` KITTI detections with finite boxes |
| #879 | C `deepstream-nvocdr-app` | **Unsupported:** external nvOCDR model repository and OCR inference service required |
| #880 | C `deepstream-pose-classification` | Raw logits matching `[0, 0, 0, 4, 0, 0]`, yielding `standing`; H.265 MP4 output |
| #881 | C `deepstream_custom_preprocessing_app` | **Unsupported on AMD:** canonical `roi_conversion.cu` requires nvcc/CUDA; no HIP port exists |
| #882 | C `deepstream_lpr_app` | Native `Plate License ABC123` output and at least eight metadata-bearing frames |
| #883 | Python `tao_detection` | Rendered detection and instance-mask videos matching their reviewed goldens |
| #884 | Python `tao_segmentation` | Decodable rendered semantic-segmentation video matching its reviewed golden |
| #885 | Python `deepstream-mdx-perception-app` | Decodable rendered detection video matching its reviewed golden |
| #886 | Python `deepstream-nvocdr-app` | **Unsupported:** external nvOCDR model repository and OCR inference service required |
| #887 | Python `deepstream-pose-classification` | Raw logits matching `[0, 0, 0, 4, 0, 0]`, yielding `standing` |
| #888 | Python `deepstream_lpr_app` | Decodable rendered LPR video matching its reviewed golden |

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
NVIDIA results are not claimed: Mainstream currently has no NVIDIA inference/video
backend for these applications. That is unsupported, not a hardware SKIP.

## Results

On 2026-11-10, the full Mainstream build succeeded on the um890pro with ROCm
7.2 and an AMD Radeon RX 7900 XT. The no-capture CTest run passed all 13 tests:
the output-oracle unit test and 12 hardware variants covering the 11 supported
applications. `tao_apps_catalog_source` separately verified all 14 canonical application
paths and the exact submodule pin. C classifier produced `vehicle`; C and Python
pose produced `standing`; C MDX produced eight valid KITTI detections; C LPR
printed `ABC123` on all eight frames. Every video oracle decoded all eight frames.
The three unsupported entries (#879, #881, #886) remain documented above and are
not included in the pass count. NVIDIA remains unsupported and unverified.
