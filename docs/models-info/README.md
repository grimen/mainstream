# Validation model matrix (not committed — reproducible)

Weights live in `docs/research/inference/models/` and `tests/models/` (gitignored). Fetch:

```bash
scripts/fetch-models.sh            # download + sha256
scripts/fetch-models.sh --check    # verify present files; missing is OK (cpu-ci)
# User CLI demo: one verified model, only in the project directory
scripts/fetch-models.sh --only yolo11n --dest /path/to/project/models --dest-only
```

`--only` accepts `yolo11n`, `yolo11n-seg`, `resnet50`, or `omz`. `--dest-only` requires `--dest` and suppresses writes to the runtime checkout. Omitting both options preserves the full-matrix behavior.

B4 (`tests/libs/infer/providers/migraphx/functional/test_functional.c`) and nvinfer functional tests search `$MAINSTREAM_MODELS_DIR`, `tests/models/`, then `docs/research/inference/models/`. Do not `git add -f` `*.onnx` / `*.mxr`.

| Model | Source URL | sha256 | Slot |
|---|---|---|---|
| yolo11n.onnx | https://github.com/ultralytics/assets/releases/download/v8.3.0/yolo11n.onnx | `634279b40c07c6391472c51ad45b81ebc48706a9a1fe72dd3396322acd0c053b` | primary detector (dynamic dims! → compile-per-shape) |
| yolo11n-seg.onnx | https://github.com/ultralytics/assets/releases/download/v8.3.0/yolo11n-seg.onnx | `0bc32bc92e985b881141ef9bd2216e2a746f70519d0d24da9fc85decc4428cf4` | segmentation (static 1×3×640×640) |
| resnet50-v2-7.onnx | https://media.githubusercontent.com/media/onnx/models/main/validated/vision/classification/resnet/model/resnet50-v2-7.onnx | `79102261eb6e5fd7af5d27f41316293e388c5cb691e5d25bfb035c4f64fefe31` | secondary classifier (8 op types) |
| person-detection-retail-0013.onnx | OMZ IR (Apache-2.0) converted to ONNX — see below | `c8e581c8e47af217b3d1f64f5cc67b03a0c54a43cec28df9a49157f67f1264a9` | PeopleNet-like detector (static 1×3×320×544) |

`yolov8n.onnx` / `yolov8s.onnx` / `yolov8n-seg.onnx` are accepted aliases in the functional tests; this matrix uses the yolo11n pair already inventoried here.

## OMZ person-detection-retail-0013 (IR → ONNX)

Intel Open Model Zoo ships this model as OpenVINO IR, not ONNX:

| File | URL | sha256 |
|---|---|---|
| person-detection-retail-0013.xml | https://storage.openvinotoolkit.org/repositories/open_model_zoo/2023.0/models_bin/1/person-detection-retail-0013/FP32/person-detection-retail-0013.xml | `33acc96a73898256a127a53af71b6bfb169df83bd514984b01beacbcf7b2cc04` |
| person-detection-retail-0013.bin | https://storage.openvinotoolkit.org/repositories/open_model_zoo/2023.0/models_bin/1/person-detection-retail-0013/FP32/person-detection-retail-0013.bin | `f3731a76de6a26ef7f380a08831bc13d74fc1e6ae774fd9ea30267a487084f2c` |

`scripts/fetch-models.sh` converts the IR at opset 13 with pinned `openvino==2026.4.0`, `openvino2onnx==1.1.0`, `onnx==1.23.0`, `numpy==2.1.3`, and `protobuf==7.36.2`. It replaces OpenVINO's unsupported final `DetectionOutput` with its three float32 SSD head inputs: box offsets `[1,32640]`, two-class scores `[1,16320]`, and priors `[1,2,32640]`. These are raw detector tensors; a consumer must decode boxes and apply nonmaximum suppression. It orders independent nodes deterministically before serialization because openvino2onnx emits them in varying order. The resulting ONNX passes the stock checker. Previously downloaded ONNX files with the old hash are replaced on the next fetch.

License: [Apache-2.0](https://raw.githubusercontent.com/openvinotoolkit/open_model_zoo/master/LICENSE). yolo11n weights are Ultralytics (see their release). ResNet-50 v2-7 is ONNX Model Zoo.

Op inventory: `models-op-inventory.txt` (max 22 op types across the ultralytics+ResNet rows; yolo11n has dynamic dims → compile-per-shape).

The B4 matrix passes `yolo11n` an explicit `[batch, 3, 640, 640]` input shape because MIGraphX's default-dimension option fills every dynamic axis. MIGraphX rejects a batch-8 input override for the pinned `yolo11n-seg` and OMZ person detector exports. Both graphs contain fixed `Reshape` dimensions with a leading 1. `nvinfer` falls back to running batch-1 chunks when the pipeline requests batch 8. The OMZ example consumes `3;320;544` images and exposes the raw detector tensors. The RX 7900 XT measured 93.5 FPS for segmentation and 233.6 FPS for the OMZ detector at the batch-8 pipeline setting. The measured execution geometry and the native batch-8 control are recorded in the [B4 results](../research/inference/B4-RESULTS.md).
