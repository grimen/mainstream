# SPDX-License-Identifier: Apache-2.0
import unittest

from acceptance import acceptance_verdict
from compare_e2e import exit_status, resource_audit_state
from compare_results import series_name
from environment import hardware_reference, recorded_gpus

ROCMINFO = """ROCk module version 6.16.6 is loaded
=====================
HSA Agents
==========
*******
Agent 1
*******
  Name:                    Example CPU w/ Integrated Graphics
  Marketing Name:          Example CPU w/ Integrated Graphics
  Device Type:             CPU
*******
Agent 2
*******
  Name:                    gfx1100
  Marketing Name:          AMD Radeon RX 7900 XT
  Device Type:             GPU
  ISA Info:
    ISA 1
      Name:                    amdgcn-amd-amdhsa--gfx1100
*** Done ***
"""


def amd_environment(stdout=ROCMINFO, returncode=0):
    return {
        "probes": [
            {"command": ["/opt/rocm/bin/rocminfo"], "returncode": returncode, "stdout": stdout},
            {"command": ["pacman", "-Q"], "returncode": 0, "stdout": "migraphx 7.2.3-7"},
        ]
    }


def nvidia_environment(stdout="NVIDIA GeForce RTX 4060 Laptop GPU, 580.196.07"):
    return {
        "probes": [
            {
                "command": [
                    "nvidia-smi",
                    "--query-gpu=name,driver_version",
                    "--format=csv,noheader",
                ],
                "returncode": 0,
                "stdout": stdout,
            }
        ]
    }


class HardwareReferenceTests(unittest.TestCase):
    def test_gpu_names_come_from_the_recorded_probes(self):
        self.assertEqual(recorded_gpus(amd_environment(), "amd"), ["AMD Radeon RX 7900 XT"])
        self.assertEqual(
            recorded_gpus(nvidia_environment(), "nvidia"), ["NVIDIA GeForce RTX 4060 Laptop GPU"]
        )
        two = ROCMINFO.replace(
            "*** Done ***",
            "Agent 3\n  Marketing Name:          AMD Radeon 780M Graphics\n"
            "  Device Type:             GPU\n*** Done ***",
        )
        self.assertEqual(
            recorded_gpus(amd_environment(two), "amd"),
            ["AMD Radeon RX 7900 XT", "AMD Radeon 780M Graphics"],
        )

    def test_missing_or_failed_probes_name_no_gpu(self):
        self.assertEqual(recorded_gpus({}, "amd"), [])
        self.assertEqual(recorded_gpus({"probes": [{"command": ["rocminfo"]}]}, "amd"), [])
        self.assertEqual(recorded_gpus(amd_environment(returncode=1), "amd"), [])
        failed = {"probes": [{"command": ["nvidia-smi"], "error": "No such file"}]}
        self.assertEqual(recorded_gpus(failed, "nvidia"), [])
        # A probe of one runtime never names the other runtime's hardware.
        self.assertEqual(recorded_gpus(nvidia_environment(), "amd"), [])

    def test_reference_pair_needs_a_declaration_that_matches_the_recorded_gpus(self):
        amd, nvidia = amd_environment(), nvidia_environment()
        undeclared = hardware_reference(amd, nvidia)
        self.assertFalse(undeclared["pair_confirmed"])
        self.assertIn("AMD Radeon RX 7900 XT", undeclared["description"])
        self.assertIn("NVIDIA GeForce RTX 4060 Laptop GPU", undeclared["description"])
        self.assertIn("not declared", undeclared["description"])
        # A desktop and a laptop GPU of different classes are a valid pair once
        # declared: the pair names the hardware, it does not claim equivalence.
        declared = ("AMD Radeon RX 7900 XT", "NVIDIA GeForce RTX 4060 Laptop GPU")
        confirmed = hardware_reference(amd, nvidia, declared)
        self.assertTrue(confirmed["pair_confirmed"])
        self.assertEqual(
            confirmed["description"],
            "AMD Radeon RX 7900 XT vs NVIDIA GeForce RTX 4060 Laptop GPU; declared reference pair",
        )
        # A declaration about other machines does not transfer to this evidence.
        other = ("AMD Radeon RX 7900 XT", "NVIDIA GeForce RTX 4080")
        mismatch = hardware_reference(amd, nvidia, other)
        self.assertFalse(mismatch["pair_confirmed"])
        self.assertIn("does not match", mismatch["description"])
        self.assertIn("NVIDIA GeForce RTX 4060 Laptop GPU", mismatch["description"])
        self.assertFalse(hardware_reference({}, nvidia, declared)["pair_confirmed"])
        self.assertFalse(hardware_reference(amd, {}, declared)["pair_confirmed"])
        self.assertIn("unrecorded", hardware_reference({}, {})["description"])

    def test_series_name_follows_the_recorded_hardware(self):
        reference = hardware_reference(amd_environment(), nvidia_environment())
        self.assertEqual(
            series_name("yolov8s.onnx", reference),
            "yolov8s.onnx-nvidia-geforce-rtx-4060-laptop-gpu-vs-amd-radeon-rx-7900-xt",
        )
        self.assertEqual(
            series_name("yolov8s.onnx", hardware_reference({}, {})),
            "yolov8s.onnx-unrecorded-nvidia-gpu-vs-unrecorded-amd-gpu",
        )


class VerdictTests(unittest.TestCase):
    def test_parity_needs_passed_gates_a_bound_engine_and_a_confirmed_reference_pair(self):
        passed = ["pass", "pass", "pass"]
        self.assertEqual(acceptance_verdict([], passed, "bound", True), "parity")
        self.assertEqual(
            acceptance_verdict([], passed, "bound", False), "reference_pair_undeclared"
        )
        self.assertEqual(
            acceptance_verdict([], passed, "unbound", True), "reference_engine_unbound"
        )
        self.assertEqual(acceptance_verdict([], passed, "mismatch", True), "incomplete")
        self.assertEqual(acceptance_verdict(["missing"], passed, "bound", True), "incomplete")
        self.assertEqual(
            acceptance_verdict([], ["pass", "unmeasured", "fail"], "bound", True), "incomplete"
        )
        self.assertEqual(acceptance_verdict([], ["pass", "fail"], "bound", True), "targets_not_met")
        self.assertEqual(acceptance_verdict([], [], "bound", True), "incomplete")

    def test_resource_audit_is_unmeasured_until_a_valid_proof_is_supplied(self):
        self.assertEqual(resource_audit_state(None), "unmeasured")
        self.assertEqual(resource_audit_state({"valid": True, "failures": []}), "pass")
        self.assertEqual(resource_audit_state({"valid": False, "failures": ["x"]}), "fail")
        self.assertEqual(resource_audit_state({"valid": True, "failures": ["x"]}), "fail")
        self.assertEqual(resource_audit_state({}), "fail")
        self.assertEqual(resource_audit_state([]), "fail")

    def test_comparison_exit_status_is_nonzero_for_errors_and_failed_or_unmeasured_gates(self):
        self.assertEqual(exit_status({"acceptance": "parity", "errors": []}), 0)
        # Valid evidence with every gate met; only the reference's standing is open.
        self.assertEqual(exit_status({"acceptance": "reference_pair_undeclared", "errors": []}), 0)
        self.assertEqual(exit_status({"acceptance": "reference_engine_unbound", "errors": []}), 0)
        self.assertEqual(exit_status({"acceptance": "targets_not_met", "errors": []}), 1)
        self.assertEqual(exit_status({"acceptance": "incomplete", "errors": []}), 1)
        self.assertEqual(exit_status({"acceptance": "parity", "errors": ["x"]}), 1)
        self.assertEqual(exit_status({}), 1)


if __name__ == "__main__":
    unittest.main()
