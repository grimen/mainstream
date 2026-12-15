# Mainstream Accuracy Evaluation & Quantization Drift Tool

Portable KITTI detection accuracy evaluator (`eval_kitti.py`, stdlib only) for
DeepStream `gie-kitti-output-dir` and `kitti-track-output-dir` outputs on AMD
ROCm / MIGraphX and CPU backends.

## Capabilities

- Computes exact 2D IoU, greedy 1-to-1 TP/FP matching, per-class precision /
  recall / F1 / AP, `mAP@0.50`, and COCO-style `mAP@0.50:0.95`.
- Compares FP32 baseline runs against FP16 or INT8 MIGraphX quantized runs and
  gates accuracy regression via `--max-drop`.

## Usage

```sh
python3 tools/accuracy/eval_kitti.py eval \
  --gt-dir ./gt_kitti --pred-dir ./kitti_fp16 --min-map50 0.75

python3 tools/accuracy/eval_kitti.py compare \
  --gt-dir ./gt_kitti --baseline-dir ./kitti_fp32 --candidate-dir ./kitti_int8 \
  --max-drop 0.02
```
