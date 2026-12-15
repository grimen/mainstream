#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Portable / AMD multi-camera calibration tool compatible with DeepStream AutoMagicCalib.

Implements Hartley-normalized Direct Linear Transform (DLT) camera calibration,
exact RQ decomposition (P = K [R|t] with positive K diagonal, R^T R = I, det(R) = +1),
schema + geometric validation, and reprojection error evaluation for DeepStream 9.1
AutoMagicCalib `calibration.json` files (used by MV3DT and multi-camera pipelines).
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from pathlib import Path
from typing import Any

import numpy as np


def _normalize_points(pts: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Hartley isotropic normalization for N x D points."""
    dim = pts.shape[1]
    centroid = np.mean(pts, axis=0)
    shifted = pts - centroid
    dists = np.linalg.norm(shifted, axis=1)
    mean_dist = float(np.mean(dists))
    if not math.isfinite(mean_dist) or mean_dist < 1e-12:
        raise ValueError("Degenerate point configuration: points are coincident")
    scale = math.sqrt(dim) / mean_dist
    transform = np.eye(dim + 1, dtype=np.float64)
    transform[:dim, :dim] *= scale
    transform[:dim, dim] = -scale * centroid
    hom = np.hstack([pts, np.ones((pts.shape[0], 1), dtype=np.float64)])
    norm_hom = (transform @ hom.T).T
    return norm_hom[:, :dim], transform


def _rq_decompose(m: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Decompose 3x3 matrix M = K @ R with K upper-triangular (positive diag) and R orthogonal."""
    j = np.fliplr(np.eye(3, dtype=np.float64))
    q_qr, r_qr = np.linalg.qr(j @ m.T @ j)
    k = j @ r_qr.T @ j
    r = j @ q_qr.T @ j
    signs = np.where(np.diag(k) < 0.0, -1.0, 1.0)
    d = np.diag(signs)
    k = k @ d
    r = d @ r
    return k, r


def calibrate_camera(
    sensor_id: str,
    points3d: np.ndarray | list[list[float]],
    points2d: np.ndarray | list[list[float]],
    frame_width: int,
    frame_height: int,
) -> dict[str, Any]:
    """Calibrate one pinhole camera from 3D-2D correspondences using normalized DLT + RQ."""
    if not sensor_id or not isinstance(sensor_id, str):
        raise ValueError("sensor_id must be a non-empty string")
    if frame_width <= 0 or frame_height <= 0:
        raise ValueError("frame_width and frame_height must be positive integers")

    pts3 = np.asarray(points3d, dtype=np.float64)
    pts2 = np.asarray(points2d, dtype=np.float64)
    if pts3.ndim != 2 or pts3.shape[1] != 3:
        raise ValueError("points3d must have shape (N, 3)")
    if pts2.ndim != 2 or pts2.shape[1] != 2:
        raise ValueError("points2d must have shape (N, 2)")
    if pts3.shape[0] != pts2.shape[0]:
        raise ValueError("points3d and points2d must have the same number of rows")
    if pts3.shape[0] < 6:
        raise ValueError("At least 6 non-coplanar 3D-2D correspondences are required")

    pts3_n, t3 = _normalize_points(pts3)
    pts2_n, t2 = _normalize_points(pts2)

    n = pts3.shape[0]
    a = np.zeros((2 * n, 12), dtype=np.float64)
    for i in range(n):
        x, y, z = pts3_n[i]
        u, v = pts2_n[i]
        a[2 * i] = [x, y, z, 1.0, 0.0, 0.0, 0.0, 0.0, -u * x, -u * y, -u * z, -u]
        a[2 * i + 1] = [0.0, 0.0, 0.0, 0.0, x, y, z, 1.0, -v * x, -v * y, -v * z, -v]

    _, s_vals, vt = np.linalg.svd(a)
    if s_vals.shape[0] < 11 or s_vals[-2] < 1e-10:
        raise ValueError("Degenerate correspondence geometry (coplanar or collinear points)")

    p_norm = vt[-1].reshape(3, 4)
    p = np.linalg.inv(t2) @ p_norm @ t3

    k, r = _rq_decompose(p[:, :3])
    if float(np.linalg.det(r)) < 0.0:
        p = -p
        r = -r

    scale = float(k[2, 2])
    if abs(scale) < 1e-12:
        raise ValueError("Degenerate intrinsic matrix (K[2,2] == 0)")
    k = k / scale
    p = p / scale
    # Clean numerical noise below diagonal of K.
    k[1, 0] = 0.0
    k[2, 0] = 0.0
    k[2, 1] = 0.0
    k[2, 2] = 1.0

    t_vec = np.linalg.solve(k, p[:, 3])
    extrinsic = np.hstack([r, t_vec.reshape(3, 1)])
    cam_matrix = k @ extrinsic

    return {
        "id": sensor_id,
        "intrinsicMatrix": k.tolist(),
        "extrinsicMatrix": extrinsic.tolist(),
        "attributes": [
            {"name": "frameWidth", "value": int(frame_width)},
            {"name": "frameHeight", "value": int(frame_height)},
        ],
        "cameraMatrix": cam_matrix.tolist(),
    }


def calibrate_rig(correspondences: dict[str, Any]) -> dict[str, Any]:
    """Calibrate all sensors in a multi-camera rig into an AMC calibration.json dict."""
    sensors_in = correspondences.get("sensors")
    if not isinstance(sensors_in, list) or not sensors_in:
        raise ValueError("correspondences must contain a non-empty 'sensors' list")
    seen: set[str] = set()
    sensors_out = []
    for entry in sensors_in:
        sid = entry.get("id")
        if sid in seen:
            raise ValueError(f"Duplicate sensor id: {sid}")
        seen.add(sid)
        sensors_out.append(
            calibrate_camera(
                sensor_id=sid,
                points3d=entry["points3d"],
                points2d=entry["points2d"],
                frame_width=int(entry["frameWidth"]),
                frame_height=int(entry["frameHeight"]),
            )
        )
    return {"sensors": sensors_out}


def validate_calibration(calib: dict[str, Any], tol: float = 1e-3) -> dict[str, Any]:
    """Validate DeepStream AutoMagicCalib calibration.json schema and geometry invariants."""
    errors: list[str] = []
    if not isinstance(calib, dict) or not isinstance(calib.get("sensors"), list):
        return {"valid": False, "sensor_count": 0, "errors": ["Top-level 'sensors' list required"]}

    sensors = calib["sensors"]
    if not sensors:
        errors.append("'sensors' list must not be empty")

    seen_ids: set[str] = set()
    for idx, sensor in enumerate(sensors):
        prefix = f"sensors[{idx}]"
        if not isinstance(sensor, dict):
            errors.append(f"{prefix}: expected object")
            continue
        sid = sensor.get("id")
        if not isinstance(sid, str) or not sid.strip():
            errors.append(f"{prefix}: missing non-empty string 'id'")
        elif sid in seen_ids:
            errors.append(f"{prefix}: duplicate sensor id '{sid}'")
        else:
            seen_ids.add(sid)
            prefix = f"sensor '{sid}'"

        # Attributes: frameWidth and frameHeight required
        attrs = sensor.get("attributes")
        if not isinstance(attrs, list):
            errors.append(f"{prefix}: missing 'attributes' list")
        else:
            attr_map = {a.get("name"): a.get("value") for a in attrs if isinstance(a, dict)}
            for req in ("frameWidth", "frameHeight"):
                val = attr_map.get(req)
                if not isinstance(val, (int, float)) or val <= 0:
                    errors.append(f"{prefix}: missing positive '{req}' attribute")

        # Matrices
        try:
            k = np.asarray(sensor["intrinsicMatrix"], dtype=np.float64)
            ext = np.asarray(sensor["extrinsicMatrix"], dtype=np.float64)
            p = np.asarray(sensor["cameraMatrix"], dtype=np.float64)
        except (KeyError, TypeError, ValueError) as exc:
            errors.append(f"{prefix}: invalid or missing matrix ({exc})")
            continue

        if k.shape != (3, 3):
            errors.append(f"{prefix}: intrinsicMatrix must be 3x3, got {k.shape}")
            continue
        if ext.shape != (3, 4):
            errors.append(f"{prefix}: extrinsicMatrix must be 3x4, got {ext.shape}")
            continue
        if p.shape != (3, 4):
            errors.append(f"{prefix}: cameraMatrix must be 3x4, got {p.shape}")
            continue

        if not (np.all(np.isfinite(k)) and np.all(np.isfinite(ext)) and np.all(np.isfinite(p))):
            errors.append(f"{prefix}: matrices must contain finite numbers")
            continue

        # Intrinsic invariants
        if k[0, 0] <= 0.0 or k[1, 1] <= 0.0 or abs(k[2, 2] - 1.0) > tol:
            errors.append(f"{prefix}: intrinsicMatrix must have fx>0, fy>0, K[2,2]==1")
        if max(abs(k[1, 0]), abs(k[2, 0]), abs(k[2, 1])) > tol:
            errors.append(f"{prefix}: intrinsicMatrix must be upper-triangular")

        # Rotation invariants
        r = ext[:, :3]
        ortho_err = float(np.max(np.abs(r.T @ r - np.eye(3))))
        det_r = float(np.linalg.det(r))
        if ortho_err > tol:
            errors.append(f"{prefix}: rotation matrix not orthonormal (max err {ortho_err:.3e})")
        if abs(det_r - 1.0) > tol:
            errors.append(f"{prefix}: rotation matrix must have det(R)=+1 (got {det_r:.6f})")

        # Projection consistency P = K @ [R|t]
        expected_p = k @ ext
        p_err = float(np.max(np.abs(p - expected_p)))
        rel_scale = max(1.0, float(np.max(np.abs(expected_p))))
        if p_err > tol * rel_scale:
            errors.append(
                f"{prefix}: cameraMatrix != intrinsicMatrix @ extrinsicMatrix (err {p_err:.3e})"
            )

    return {"valid": len(errors) == 0, "sensor_count": len(sensors), "errors": errors}


def evaluate_sensor(
    sensor: dict[str, Any],
    points3d: np.ndarray | list[list[float]],
    points2d: np.ndarray | list[list[float]],
) -> dict[str, Any]:
    """Compute reprojection RMSE and max pixel error for one sensor."""
    p = np.asarray(sensor["cameraMatrix"], dtype=np.float64)
    pts3 = np.asarray(points3d, dtype=np.float64)
    pts2 = np.asarray(points2d, dtype=np.float64)
    hom = np.hstack([pts3, np.ones((pts3.shape[0], 1), dtype=np.float64)])
    proj = (p @ hom.T).T
    if np.any(np.abs(proj[:, 2]) < 1e-12):
        raise ValueError(f"Sensor '{sensor.get('id')}': point projects onto camera plane (z == 0)")
    pred = proj[:, :2] / proj[:, 2:3]
    errs = np.linalg.norm(pred - pts2, axis=1)
    return {
        "id": sensor["id"],
        "num_points": int(pts3.shape[0]),
        "rmse_px": float(np.sqrt(np.mean(errs**2))),
        "mean_error_px": float(np.mean(errs)),
        "max_error_px": float(np.max(errs)),
    }


def evaluate_calibration(calib: dict[str, Any], correspondences: dict[str, Any]) -> dict[str, Any]:
    """Evaluate reprojection accuracy across all sensors in a calibration.json."""
    by_id = {s["id"]: s for s in calib.get("sensors", [])}
    per_sensor = []
    sq_sum = 0.0
    total_pts = 0
    max_err = 0.0
    for entry in correspondences.get("sensors", []):
        sid = entry["id"]
        if sid not in by_id:
            raise ValueError(f"Sensor '{sid}' missing from calibration.json")
        m = evaluate_sensor(by_id[sid], entry["points3d"], entry["points2d"])
        per_sensor.append(m)
        sq_sum += (m["rmse_px"] ** 2) * m["num_points"]
        total_pts += m["num_points"]
        max_err = max(max_err, m["max_error_px"])
    overall_rmse = math.sqrt(sq_sum / total_pts) if total_pts else 0.0
    return {
        "sensor_count": len(per_sensor),
        "total_points": total_pts,
        "overall_rmse_px": overall_rmse,
        "max_error_px": max_err,
        "per_sensor": per_sensor,
    }


def _cmd_calibrate(args: argparse.Namespace) -> int:
    data = json.loads(Path(args.input).read_text(encoding="utf-8"))
    calib = calibrate_rig(data)
    out = Path(args.output)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(calib, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"written": str(out), "sensor_count": len(calib["sensors"])}))
    return 0


def _cmd_validate(args: argparse.Namespace) -> int:
    calib = json.loads(Path(args.calibration).read_text(encoding="utf-8"))
    report = validate_calibration(calib, tol=args.tol)
    print(json.dumps(report, indent=2))
    return 0 if report["valid"] else 1


def _cmd_evaluate(args: argparse.Namespace) -> int:
    calib = json.loads(Path(args.calibration).read_text(encoding="utf-8"))
    corr = json.loads(Path(args.correspondences).read_text(encoding="utf-8"))
    report = evaluate_calibration(calib, corr)
    print(json.dumps(report, indent=2))
    if args.max_rmse_px is not None and report["overall_rmse_px"] > args.max_rmse_px:
        return 1
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="AMD/portable AutoMagicCalib calibration.json generator, validator, and evaluator."
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_cal = sub.add_parser(
        "calibrate", help="Calibrate multi-camera rig from 3D-2D correspondences"
    )
    p_cal.add_argument("--input", required=True, help="Input correspondences JSON")
    p_cal.add_argument("--output", required=True, help="Output calibration.json path")
    p_cal.set_defaults(func=_cmd_calibrate)

    p_val = sub.add_parser("validate", help="Validate calibration.json schema and geometry")
    p_val.add_argument("--calibration", required=True, help="calibration.json path")
    p_val.add_argument("--tol", type=float, default=1e-3, help="Numerical tolerance")
    p_val.set_defaults(func=_cmd_validate)

    p_eval = sub.add_parser("evaluate", help="Evaluate reprojection error against correspondences")
    p_eval.add_argument("--calibration", required=True, help="calibration.json path")
    p_eval.add_argument(
        "--correspondences", required=True, help="Ground-truth correspondences JSON"
    )
    p_eval.add_argument(
        "--max-rmse-px", type=float, default=None, help="Fail if RMSE exceeds pixels"
    )
    p_eval.set_defaults(func=_cmd_evaluate)

    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    sys.exit(main())
