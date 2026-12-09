# SPDX-License-Identifier: Apache-2.0
"""CPU contract for the linked bodypose payload object."""

import json
import os
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

import capture

ROOT = Path(os.environ["BODYPOSE_PAYLOAD_SCHEMA_ROOT"])
DRIVER = os.environ["BODYPOSE_PAYLOAD_SCHEMA_DRIVER"]
LIB = os.environ["BODYPOSE_PAYLOAD_SCHEMA_LIB"]
PAYLOAD_CPP = (
    ROOT
    / "src/apps/reference_apps/deepstream-bodypose-3d/sources/deepstream-sdk/eventmsg_payload.cpp"
)
SCHEMA_H = ROOT / "includes/nvdsmeta_schema.h"


def token(exc):
    return str(exc).split(":", 1)[0]


class PayloadContract(unittest.TestCase):
    def test_payload_source_uses_private_names(self):
        source = PAYLOAD_CPP.read_text()
        header = SCHEMA_H.read_text()
        self.assertNotIn("typedef struct NvDsJoint", source)
        self.assertNotIn("typedef struct NvDsJoints", source)
        self.assertIn("typedef struct BodyPosePayloadJoint", source)
        self.assertIn("typedef struct NvDsJoint", header)
        self.assertIn("typedef struct NvDsJoints", header)

    def test_driver_links_payload_object(self):
        ldd = subprocess.check_output(["ldd", DRIVER], text=True)
        self.assertIn(os.path.basename(LIB), ldd)
        symbols = subprocess.check_output(["nm", "-D", "--defined-only", LIB], text=True)
        self.assertIn("generate_event_message\n", symbols)
        self.assertIn("generate_event_message_minimal\n", symbols)
        self.assertNotIn(" NvDsJoint", symbols)

    def test_public_pose_file_matches_memory(self):
        evidence, directory = self._kept()
        try:
            hashed = capture.validate(evidence)
        finally:
            directory.cleanup()
        self.assertEqual(len(hashed["artifacts"]), 1)
        self.assertEqual(hashed["artifacts"][0]["path"], str(PAYLOAD_CPP))

    def _kept(self, **overrides):
        nonce = overrides.pop("nonce", "cpu659")
        eos = overrides.pop("eos", 1)
        bus = overrides.pop("bus", "eos")
        directory = tempfile.TemporaryDirectory()
        out = Path(directory.name)
        cmd = [
            DRIVER,
            "--mode",
            overrides.pop("mode", "public"),
            "--nonce",
            nonce,
            "--out-dir",
            str(out),
            "--eos",
            str(eos),
            "--bus",
            bus,
            "--frame",
            str(overrides.pop("frame", 7)),
            "--source",
            overrides.pop("source", "cam0"),
            "--tracking",
            str(overrides.pop("tracking", 7)),
            "--object-id",
            overrides.pop("object_id", "person"),
            "--pose-type",
            str(overrides.pop("pose_type", 2)),
            "--artifact",
            str(PAYLOAD_CPP),
        ]
        if "count" in overrides:
            cmd.extend(["--count", str(overrides.pop("count"))])
        if "nan_at" in overrides:
            cmd.extend(["--nan-at", str(overrides.pop("nan_at"))])
        if "zero_at" in overrides:
            cmd.extend(["--zero-at", str(overrides.pop("zero_at"))])
        self.assertFalse(overrides)
        proc = subprocess.run(cmd, check=False, capture_output=True, text=True)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        evidence = json.loads(proc.stdout)
        self.assertEqual(evidence["command"], cmd)
        self.assertGreater(evidence["pid"], 0)
        return evidence, directory

    def test_private_extmsg_pose_still_serializes(self):
        evidence, directory = self._kept(mode="private", pose_type=1)
        try:
            self.assertIn(
                "|#|pose3D|pelvis,1.000000,2.000000,3.000000,0.750000|",
                evidence["memory_minimal"],
            )
            capture.validate(evidence)
        finally:
            directory.cleanup()

    def _raises(self, token_name, **overrides):
        evidence, directory = self._kept(**overrides)
        try:
            with self.assertRaises(ValueError) as caught:
                capture.validate(evidence)
            self.assertEqual(token(caught.exception), token_name)
        finally:
            directory.cleanup()

    def test_wrong_count(self):
        self._raises("WRONG_COUNT", count=10)

    def test_wrong_type(self):
        self._raises("WRONG_TYPE", pose_type=9, count=34)

    def test_missing_joint(self):
        self._raises("MISSING_JOINT", zero_at=4)

    def test_nonfinite(self):
        self._raises("NON_FINITE", nan_at=0)

    def test_file_memory_mismatch(self):
        evidence, directory = self._kept()
        try:
            evidence["memory_minimal"] = evidence["memory_minimal"].replace("1.000000", "9.000000", 1)
            with self.assertRaises(ValueError) as caught:
                capture.validate(evidence)
            self.assertEqual(token(caught.exception), "MISMATCH")
        finally:
            directory.cleanup()

    def test_stale_capture(self):
        evidence, directory = self._kept()
        try:
            evidence["started_ns"] = time.time_ns() + 10**15
            with self.assertRaises(ValueError) as caught:
                capture.validate(evidence)
            self.assertEqual(token(caught.exception), "STALE")
        finally:
            directory.cleanup()

    def test_hand_authored_pid(self):
        evidence, directory = self._kept()
        try:
            evidence["pid"] = evidence["pid"] + 1
            with self.assertRaises(ValueError) as caught:
                capture.validate(evidence)
            self.assertEqual(token(caught.exception), "HAND_AUTHORED")
        finally:
            directory.cleanup()

    def test_absent_eos(self):
        self._raises("ABSENT_EOS", eos=0, bus="none")

    def test_capture_destination_must_exist(self):
        missing = Path(tempfile.mkdtemp()) / "absent"
        proc = subprocess.run(
            [DRIVER, "--mode", "public", "--nonce", "cpu659", "--out-dir", str(missing), "--eos", "1"],
            check=False,
            capture_output=True,
            text=True,
        )
        self.assertEqual(proc.returncode, 2, proc.stderr)
        self.assertIn("GENERATOR_FAILED", proc.stderr)

    def test_prerequisites_reject_missing_models(self):
        with tempfile.TemporaryDirectory() as directory:
            self.assertEqual(capture.prerequisites(directory), 2)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for rel in (capture.PEOPLE_ONNX, capture.POSE_ONNX):
                path = root / rel
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"not-a-real-model")
            self.assertEqual(capture.prerequisites(root), 0)


if __name__ == "__main__":
    unittest.main()
