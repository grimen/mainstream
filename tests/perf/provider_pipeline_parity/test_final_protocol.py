# SPDX-License-Identifier: Apache-2.0
import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from final_protocol import (
    CONTROLS,
    captured_controls,
    counter_file,
    counter_samples,
    execution_plan,
    source_closure,
)
from run_comparison import CELLS


class FinalProtocolTests(unittest.TestCase):
    def test_inherited_copy_control_is_recorded_with_new_controls(self):
        with patch.dict(os.environ, {"HSA_ENABLE_SDMA": "0", "MAINSTREAM_CONVERT_VA_READY": "1"}):
            controls = captured_controls()
            self.assertEqual(controls["HSA_ENABLE_SDMA"], "0")
            self.assertEqual(controls["MAINSTREAM_CONVERT_VA_READY"], "1")

    def test_resource_files_are_scoped_to_the_actual_benchmark_pid(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            self.assertIn("%p", counter_file(root, "run").name)
            counter_file(root, "run", 12).write_text('{"pid":12}\n')
            counter_file(root, "run", 99).write_text('{"pid":99}\n')
            self.assertEqual(counter_samples(root, "run", 12), [{"pid": 12}])
            counter_file(root, "run", 12).write_text('{"pid":99}\n')
            with self.assertRaises(ValueError):
                counter_samples(root, "run", 12)

    def test_complete_matched_plan_keeps_warmups_out_of_measured_sets(self):
        plan = execution_plan(CELLS, 300, 3)
        for cell in CELLS:
            measured = [r for r in plan if r["kind"] == "gpu" and r["cell"] == cell]
            self.assertEqual({r["run"] for r in measured}, {1, 2, 3})
            self.assertTrue(all(r["seconds"] == 300 for r in measured))
            warm = [r for r in plan if r["kind"] == "warmup_pipeline" and r["cell"] == cell]
            self.assertEqual(len(warm), 1)
            self.assertEqual(warm[0]["seconds"], 30)
            latency = [r for r in plan if r["kind"] == "latency" and r["cell"] == cell]
            self.assertEqual(len(latency), 1)
            self.assertTrue(all(r["fps"] == 30 and r["seconds"] == 300 for r in latency))
        providers = [r for r in plan if r["kind"] == "provider"]
        self.assertEqual(len(providers), 9)
        self.assertEqual({r["batch"] for r in providers}, {1, 4, 8})
        n16 = [r for r in plan if r["cell"] == "n16_b16_tracker0"]
        self.assertTrue(all(r["batch"] == 4 for r in n16))
        self.assertEqual(len([r for r in plan if r["kind"] == "resource"]), 2)

    def test_incomplete_duplicate_or_unknown_scope_is_rejected(self):
        for cells in ((), CELLS[:-1], (*CELLS, CELLS[0]), (*CELLS[:-1], "unknown")):
            with self.assertRaises(ValueError):
                execution_plan(cells, 300, 3)

    def test_closure_covers_public_contract_build_recipe_and_runtime(self):
        with tempfile.TemporaryDirectory() as name:
            root = Path(name)
            for path in ("includes/public.h", "src/CMakeLists.txt", "src/libs/x/impl.c"):
                file = root / path
                file.parent.mkdir(parents=True, exist_ok=True)
                file.write_text("first")
            initial = source_closure(root)
            self.assertEqual(len(initial), 3)
            (root / "includes/public.h").write_text("changed")
            self.assertNotEqual(initial, source_closure(root))

    def test_every_new_converter_and_decoder_mode_is_explicit(self):
        for name in (
            "MAINSTREAM_CONVERT_STREAM_WAIT",
            "MAINSTREAM_CONVERT_VA_READY",
            "MAINSTREAM_CONVERT_PRIVATE_STREAM",
            "MAINSTREAM_NVINFER_YOLO_GPU",
        ):
            self.assertEqual(CONTROLS[name], "1")


if __name__ == "__main__":
    unittest.main()
