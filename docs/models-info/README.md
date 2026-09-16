# Validation model matrix (not committed — reproducible)

| Model | Source URL | sha256 (prefix) | Slot |
|---|---|---|---|
| yolo11n.onnx | github.com/ultralytics/assets/releases/download/v8.3.0/yolo11n.onnx | 634279b40c07 | primary detector (dynamic dims! → compile-per-shape) |
| yolo11n-seg.onnx | …/v8.3.0/yolo11n-seg.onnx | 0bc32bc92e98 | segmentation (static 1×3×640×640) |
| resnet50-v2-7.onnx | github.com/onnx/models …/resnet/model/resnet50-v2-7.onnx | 79102261eb6e | secondary classifier (8 op types) |

Op inventory: `models-op-inventory.txt` (max 22 op types across matrix).
Download to docs/research/inference/models/ (gitignored).
