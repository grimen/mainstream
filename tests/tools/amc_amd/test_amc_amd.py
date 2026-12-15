# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Contract tests for the AMD/portable AutoMagicCalib companion tool.

Derived from the DeepStream 9.1 AutoMagicCalib calibration.json schema and
OpenCV pinhole camera projection invariants (P = K [R|t], R^T R = I, det(R) = +1).
"""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np

REPO_ROOT = Path(__file__).resolve().parents[3]
TOOL_DIR = REPO_ROOT / "tools" / "amc_amd"
CLI = TOOL_DIR / "calibrate.py"
sys.path.insert(0, str(TOOL_DIR))


# Exact two-camera rig from DeepStream AutoMagicCalib README calibration.json contract.
AMC_README_CALIBRATION = {
    "sensors": [
        {
            "id": "Camera",
            "intrinsicMatrix": [
                [1269.00511584492, -3.730349362740526e-14, 959.9999999999999],
                [0.0, 1269.0051158449194, 539.9999999999999],
                [0.0, 0.0, 0.9999999999999998],
            ],
            "extrinsicMatrix": [
                [0.9999941499743863, 0.0020258073539418126, 0.00275610623331978, 7.506433779240641],
                [0.00329149786382878, -0.3506837842628175, -0.9364881470135763, 1.2002890745303207],
                [
                    -0.0009306228113685242,
                    0.936491740251709,
                    -0.3506884006942753,
                    11.111379874347342,
                ],
            ],
            "attributes": [
                {"name": "frameWidth", "value": 1920},
                {"name": "frameHeight", "value": 1080},
            ],
            "cameraMatrix": [
                [1268.1042942335746, 901.6028305375089, -333.16335175660936, 20192.627546980937],
                [3.6743913098523424, 60.686023462551134, -1377.7799858632666, 7523.318108219307],
                [
                    -0.0009306228113685238,
                    0.9364917402517088,
                    -0.35068840069427526,
                    11.111379874347342,
                ],
            ],
        },
        {
            "id": "Camera_01",
            "intrinsicMatrix": [
                [1099.498973963849, -4.707345624410664e-14, 960.0],
                [0.0, 1099.4989739638488, 539.9999999999998],
                [0.0, 0.0, 1.0],
            ],
            "extrinsicMatrix": [
                [
                    -0.9999609312669344,
                    -0.008839453589732555,
                    5.147844000033541e-11,
                    -7.521032053009582,
                ],
                [
                    -0.004417374837733223,
                    0.4997143960386968,
                    -0.866178970647073,
                    -0.1501353870483639,
                ],
                [
                    0.007656548785712605,
                    -0.8661451301323095,
                    -0.49973392001021566,
                    10.265551144735602,
                ],
            ],
            "attributes": [
                {"name": "frameWidth", "value": 1920},
                {"name": "frameHeight", "value": 1080},
            ],
            "cameraMatrix": [
                [-1092.1057310976453, -841.2182950793291, -479.7445631532065, 1585.5620735129166],
                [-0.7223627574165982, 81.71709544806465, -1222.2192063010361, 5378.3239141418835],
                [0.0076565487857126035, -0.8661451301323094, -0.4997339200102156, 10.2655511447356],
            ],
        },
    ]
}


def _project_points(sensor: dict, world_points: np.ndarray) -> np.ndarray:
    p = np.asarray(sensor["cameraMatrix"], dtype=np.float64)
    ones = np.ones((world_points.shape[0], 1), dtype=np.float64)
    hom = np.hstack([world_points, ones])
    proj = (p @ hom.T).T
    return proj[:, :2] / proj[:, 2:3]


def _make_world_grid() -> np.ndarray:
    """Non-coplanar 3D calibration points visible to both README cameras."""
    pts = []
    for x in (-3.0, -1.0, 1.0, 3.0):
        for y in (-2.0, 0.0, 2.0):
            for z in (0.0, 1.2, 2.5):
                pts.append([x, y, z])
    return np.asarray(pts, dtype=np.float64)


class TestAutoMagicCalibAMD(unittest.TestCase):
    def test_validate_accepts_amc_readme_schema(self) -> None:
        import calibrate

        report = calibrate.validate_calibration(AMC_README_CALIBRATION)
        self.assertTrue(report["valid"], report)
        self.assertEqual(report["sensor_count"], 2)
        self.assertEqual(report["errors"], [])

    def test_dlt_rq_recovers_exact_multi_camera_rig(self) -> None:
        import calibrate

        world_pts = _make_world_grid()
        correspondences = {"sensors": []}
        for sensor in AMC_README_CALIBRATION["sensors"]:
            img_pts = _project_points(sensor, world_pts)
            correspondences["sensors"].append(
                {
                    "id": sensor["id"],
                    "frameWidth": 1920,
                    "frameHeight": 1080,
                    "points3d": world_pts.tolist(),
                    "points2d": img_pts.tolist(),
                }
            )

        calib = calibrate.calibrate_rig(correspondences)
        validation = calibrate.validate_calibration(calib)
        self.assertTrue(validation["valid"], validation)
        self.assertEqual(len(calib["sensors"]), 2)

        for orig, est in zip(AMC_README_CALIBRATION["sensors"], calib["sensors"]):
            self.assertEqual(orig["id"], est["id"])
            k_orig = np.asarray(orig["intrinsicMatrix"], dtype=np.float64)
            k_est = np.asarray(est["intrinsicMatrix"], dtype=np.float64)
            ext_orig = np.asarray(orig["extrinsicMatrix"], dtype=np.float64)
            ext_est = np.asarray(est["extrinsicMatrix"], dtype=np.float64)
            p_est = np.asarray(est["cameraMatrix"], dtype=np.float64)

            # Intrinsic recovery (fx, fy, cx, cy, skew, K[2,2] == 1)
            np.testing.assert_allclose(k_est, k_orig, rtol=1e-5, atol=1e-4)
            # Rotation and translation recovery
            np.testing.assert_allclose(ext_est, ext_orig, rtol=1e-5, atol=1e-4)
            # Projection matrix consistency P = K @ [R|t]
            np.testing.assert_allclose(p_est, k_est @ ext_est, rtol=1e-9, atol=1e-9)
            # Rotation orthonormality and right-handedness
            r = ext_est[:, :3]
            np.testing.assert_allclose(r.T @ r, np.eye(3), atol=1e-6)
            self.assertAlmostEqual(float(np.linalg.det(r)), 1.0, places=6)

        eval_report = calibrate.evaluate_calibration(calib, correspondences)
        self.assertLess(eval_report["overall_rmse_px"], 1e-4)
        self.assertLess(eval_report["max_error_px"], 1e-3)

    def test_noisy_observations_stay_subpixel(self) -> None:
        import calibrate

        rng = np.random.default_rng(42)
        world_pts = _make_world_grid()
        sensor = AMC_README_CALIBRATION["sensors"][0]
        img_pts = _project_points(sensor, world_pts) + rng.normal(
            0.0, 0.25, size=(len(world_pts), 2)
        )
        est = calibrate.calibrate_camera(
            sensor_id="Camera",
            points3d=world_pts,
            points2d=img_pts,
            frame_width=1920,
            frame_height=1080,
        )
        metrics = calibrate.evaluate_sensor(est, world_pts, img_pts)
        self.assertLess(metrics["rmse_px"], 0.6)
        self.assertEqual(metrics["num_points"], len(world_pts))

    def test_rejects_fewer_than_six_correspondences(self) -> None:
        import calibrate

        world_pts = _make_world_grid()[:5]
        img_pts = _project_points(AMC_README_CALIBRATION["sensors"][0], world_pts)
        with self.assertRaises(ValueError):
            calibrate.calibrate_camera("Camera", world_pts, img_pts, 1920, 1080)

    def test_rejects_invalid_calibration_schema_and_geometry(self) -> None:
        import calibrate

        # 1. Broken projection consistency (P != K @ [R|t])
        bad_p = json.loads(json.dumps(AMC_README_CALIBRATION))
        bad_p["sensors"][0]["cameraMatrix"][0][0] += 50.0
        res_p = calibrate.validate_calibration(bad_p)
        self.assertFalse(res_p["valid"])
        self.assertTrue(any("cameraMatrix" in e for e in res_p["errors"]))

        # 2. Left-handed rotation (det(R) == -1)
        bad_r = json.loads(json.dumps(AMC_README_CALIBRATION))
        bad_r["sensors"][0]["extrinsicMatrix"][0] = [
            -x for x in bad_r["sensors"][0]["extrinsicMatrix"][0]
        ]
        res_r = calibrate.validate_calibration(bad_r)
        self.assertFalse(res_r["valid"])
        self.assertTrue(any("det" in e or "rotation" in e for e in res_r["errors"]))

        # 3. Duplicate sensor IDs
        dup = json.loads(json.dumps(AMC_README_CALIBRATION))
        dup["sensors"][1]["id"] = dup["sensors"][0]["id"]
        res_dup = calibrate.validate_calibration(dup)
        self.assertFalse(res_dup["valid"])
        self.assertTrue(any("duplicate" in e.lower() for e in res_dup["errors"]))

        # 4. Missing frameWidth attribute
        no_attr = json.loads(json.dumps(AMC_README_CALIBRATION))
        no_attr["sensors"][0]["attributes"] = [{"name": "frameHeight", "value": 1080}]
        res_attr = calibrate.validate_calibration(no_attr)
        self.assertFalse(res_attr["valid"])
        self.assertTrue(any("frameWidth" in e for e in res_attr["errors"]))

    def test_cli_roundtrip_calibrate_validate_evaluate(self) -> None:
        world_pts = _make_world_grid()
        correspondences = {
            "sensors": [
                {
                    "id": s["id"],
                    "frameWidth": 1920,
                    "frameHeight": 1080,
                    "points3d": world_pts.tolist(),
                    "points2d": _project_points(s, world_pts).tolist(),
                }
                for s in AMC_README_CALIBRATION["sensors"]
            ]
        }
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            corr_file = tmp_path / "correspondences.json"
            calib_file = tmp_path / "calibration.json"
            corr_file.write_text(json.dumps(correspondences), encoding="utf-8")

            r_cal = subprocess.run(
                [
                    sys.executable,
                    str(CLI),
                    "calibrate",
                    "--input",
                    str(corr_file),
                    "--output",
                    str(calib_file),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_cal.returncode, 0, r_cal.stderr)
            self.assertTrue(calib_file.exists())

            r_val = subprocess.run(
                [sys.executable, str(CLI), "validate", "--calibration", str(calib_file)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_val.returncode, 0, r_val.stderr)
            val_json = json.loads(r_val.stdout)
            self.assertTrue(val_json["valid"])

            r_eval = subprocess.run(
                [
                    sys.executable,
                    str(CLI),
                    "evaluate",
                    "--calibration",
                    str(calib_file),
                    "--correspondences",
                    str(corr_file),
                    "--max-rmse-px",
                    "0.5",
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_eval.returncode, 0, r_eval.stderr)
            eval_json = json.loads(r_eval.stdout)
            self.assertLess(eval_json["overall_rmse_px"], 0.01)


if __name__ == "__main__":
    unittest.main()
