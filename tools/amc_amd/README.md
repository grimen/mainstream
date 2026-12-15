# AutoMagicCalib AMD / Portable Calibration Tool

Portable, hardware-neutral camera calibration companion for DeepStream 9.1
AutoMagicCalib (`calibration.json`) and Multi-View 3D Tracking (MV3DT) on AMD
ROCm / CPU systems without NVIDIA TensorRT containers.

## What it provides

- **Calibrate** (`calibrate.py calibrate`): Hartley-normalized Direct Linear
  Transform (DLT) with exact RQ decomposition producing OpenCV-compatible
  `intrinsicMatrix` ($K$), `extrinsicMatrix` ($[R|t]$ with $R^T R = I$,
  $\det(R) = +1$), and `cameraMatrix` ($P = K[R|t]$) in DeepStream
  AutoMagicCalib's `calibration.json` schema.
- **Validate** (`calibrate.py validate`): checks `calibration.json` schema,
  required `frameWidth` / `frameHeight` attributes, unique sensor IDs, upper-
  triangular $K$, orthonormal right-handed $R$, and $P = K[R|t]$ consistency.
- **Evaluate** (`calibrate.py evaluate`): measures per-sensor and overall
  reprojection RMSE / max pixel error with an optional `--max-rmse-px` gate.

## Usage

```sh
python3 tools/amc_amd/calibrate.py calibrate \
  --input correspondences.json --output calibration.json

python3 tools/amc_amd/calibrate.py validate --calibration calibration.json

python3 tools/amc_amd/calibrate.py evaluate \
  --calibration calibration.json --correspondences correspondences.json \
  --max-rmse-px 1.0
```
