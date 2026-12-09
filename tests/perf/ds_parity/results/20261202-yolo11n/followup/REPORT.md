# Cached-engine rerun and direct inference

Generated from `direct.json`. FP16 compute, resident float32 tensors, three-run medians.

| Cell | AMD provider FPS | NVIDIA TensorRT FPS | AMD/NVIDIA | Inference gate |
|---|---:|---:|---:|---|
| n1_b1_tracker0 | 435.451 | 1066.070 | 0.408 | fail |
| n4_b4_tracker0 | 1458.098 | 1557.440 | 0.936 | pass |
| n8_b8_tracker0 | 2225.681 | 1515.184 | 1.469 | pass |
| n4_b4_tracker1 | 1446.799 | 1558.808 | 0.928 | pass |
| n16_b16_tracker0 | unmeasured | 1456.046 | unmeasured | unmeasured |

This compares RX 7900 XT with RTX 4060 Laptop GPU and is the separate YOLO11n baseline. It does not establish same-class hardware parity or the frozen YOLOv8s reference result.

N16 AMD inference is unmeasured because its conservative inference capacity is four. Comparing that result with a B16 TensorRT engine would mix shapes.

The NVIDIA N16 cached-engine pipeline rerun has three complete 304-sample stable windows. The original short windows and all original AMD failures remain preserved in the parent directory. Direct-inference success does not override failed pipeline progress, unmeasured matched-load p99, unverified resource boundedness, or incomplete metadata/looping validation.

The old AMD source copy was nested inside another Git repository. Its recorded repo_revision can name the parent repository rather than the measured snapshot. Future runs reject that inherited revision and record source-file and loaded-plugin fingerprints. Historical missing provenance remains missing.
