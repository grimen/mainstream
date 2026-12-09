# SPDX-License-Identifier: Apache-2.0
import tempfile
import unittest
from pathlib import Path

from compare_results import engine_binding_errors
from engine_binding import audit, combine, parse_build_log, require, write_record
from environment import sha256

CELL = "n4_b4_tracker0"
MODEL = "yolov8s.onnx"


def build_log(model=MODEL, cell=CELL, verdict="PASSED"):
    command = (
        f"trtexec --onnx=/benchmark/assets/{model} "
        f"--saveEngine=/benchmark/nvidia/{cell}/model.engine "
        "--minShapes=images:1x3x640x640 --optShapes=images:4x3x640x640 "
        "--maxShapes=images:4x3x640x640 --fp16 --skipInference"
    )
    return (
        f"&&&& RUNNING TensorRT.trtexec [TensorRT v101600] [b72] # {command}\n"
        f"[I] Model: /benchmark/assets/{model}\n"
        f"&&&& {verdict} TensorRT.trtexec [TensorRT v101600] [b72] # {command}\n"
    )


class EngineBindingTests(unittest.TestCase):
    def built(self, root, log=None):
        """Lay out what a completed engine build leaves in a run root."""
        (root / "assets").mkdir()
        (root / "assets" / MODEL).write_bytes(b"pinned model bytes")
        cell = root / "nvidia" / CELL
        cell.mkdir(parents=True)
        (cell / "model.engine").write_bytes(b"serialized engine")
        (cell / "engine-build.log").write_text(log or build_log())
        return cell

    def bound(self, root):
        cell = self.built(root)
        record = write_record(root, CELL, MODEL, sha256(root / "assets" / MODEL))
        return cell, {"record_sha256": sha256(record)}

    def classify(self, root, recorded, model_sha256=None, engine_sha256=None):
        cell = root / "nvidia" / CELL
        return audit(
            root,
            CELL,
            MODEL,
            model_sha256 or sha256(root / "assets" / MODEL),
            engine_sha256 or sha256(cell / "model.engine"),
            recorded,
        )

    def test_build_log_names_the_model_and_engine_of_a_passed_build(self):
        parsed = parse_build_log(build_log())
        self.assertTrue(parsed["passed"])
        self.assertEqual(parsed["model"], "/benchmark/assets/" + MODEL)
        self.assertEqual(parsed["engine"], f"/benchmark/nvidia/{CELL}/model.engine")
        self.assertFalse(parse_build_log(build_log(verdict="FAILED"))["passed"])
        self.assertFalse(parse_build_log("")["passed"])

    def test_recorded_build_of_the_pinned_model_is_bound(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            _, recorded = self.bound(root)
            result = self.classify(root, recorded)
            self.assertEqual((result["status"], result["failures"]), ("bound", []))

    def test_evidence_without_a_build_record_is_unbound_not_accepted(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.built(root)
            result = self.classify(root, None)
            self.assertEqual(result["status"], "unbound")
            self.assertIn("engine_build_record_missing", result["failures"])
            # A bare log has no digests, so naming the right model binds nothing.
            self.assertIs(result["unhashed_build_log_names_model"], True)

    def test_record_added_outside_the_series_manifest_does_not_bind(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.bound(root)
            result = self.classify(root, None)
            self.assertEqual(result["status"], "unbound")
            self.assertIn("engine_build_record_not_in_manifest", result["failures"])

    def test_disagreeing_build_evidence_is_a_mismatch(self):
        def other_model(root, cell, recorded):
            return {"model_sha256": "0" * 64}

        def other_engine(root, cell, recorded):
            return {"engine_sha256": "1" * 64}

        def edited_log(root, cell, recorded):
            (cell / "engine-build.log").write_text(build_log(model="yolo11n.onnx"))
            return {}

        def replaced_record(root, cell, recorded):
            path = cell / "engine-build.json"
            path.write_text(path.read_text() + "\n")
            return {}

        def removed_record(root, cell, recorded):
            (cell / "engine-build.json").unlink()
            return {}

        for change in (other_model, other_engine, edited_log, replaced_record, removed_record):
            with self.subTest(change=change.__name__), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                cell, recorded = self.bound(root)
                result = self.classify(root, recorded, **change(root, cell, recorded))
                self.assertEqual(result["status"], "mismatch")
                self.assertTrue(result["failures"])

    def test_build_of_another_model_or_a_failed_build_is_never_recorded(self):
        for log in (
            build_log(model="yolo11n.onnx"),
            build_log(cell="n1_b1_tracker0"),
            build_log(verdict="FAILED"),
        ):
            with self.subTest(log=log[-60:]), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                cell = self.built(root, log)
                with self.assertRaises(SystemExit):
                    write_record(root, CELL, MODEL, sha256(root / "assets" / MODEL))
                self.assertFalse((cell / "engine-build.json").exists())
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.built(root)
            with self.assertRaises(SystemExit):
                write_record(root, CELL, MODEL, "0" * 64)

    def test_new_series_cannot_start_with_an_unbound_engine(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.built(root)
            model_sha256 = sha256(root / "assets" / MODEL)
            with self.assertRaises(SystemExit):
                require(root, MODEL, model_sha256, [CELL])
            record = write_record(root, CELL, MODEL, model_sha256)
            bindings = require(root, MODEL, model_sha256, [CELL])
            self.assertEqual(bindings[CELL]["status"], "bound")
            self.assertEqual(bindings[CELL]["record_sha256"], sha256(record))
            (root / "nvidia" / CELL / "model.engine").write_bytes(b"another engine")
            with self.assertRaises(SystemExit):
                require(root, MODEL, model_sha256, [CELL])

    def test_one_unbound_or_mismatched_cell_decides_the_series(self):
        self.assertEqual(combine(["bound", "bound"]), "bound")
        self.assertEqual(combine(["bound", "unbound"]), "unbound")
        self.assertEqual(combine(["unbound", "mismatch", "bound"]), "mismatch")
        self.assertEqual(combine([]), "unbound")
        self.assertEqual(combine(["bound", None]), "unbound")

    def test_comparison_reports_unbound_evidence_and_only_tolerates_it_on_request(self):
        unbound = {CELL: {"status": "unbound"}}
        errors, state = engine_binding_errors(unbound, {}, False)
        self.assertEqual((errors, state), ([f"nvidia_engine_unbound:{CELL}"], "unbound"))
        self.assertEqual(engine_binding_errors(unbound, {}, True), ([], "unbound"))
        errors, state = engine_binding_errors({CELL: {"status": "mismatch"}}, {}, True)
        self.assertEqual((errors, state), ([f"nvidia_engine_binding_mismatch:{CELL}"], "mismatch"))
        bound = {CELL: {"status": "bound"}}
        self.assertEqual(engine_binding_errors(bound, {}, False), ([], "bound"))
        # A direct merge that predates build records says nothing about its engines.
        errors, state = engine_binding_errors(bound, {"_series": {}}, False)
        self.assertEqual((errors, state), (["direct_nvidia_engine_unbound"], "unbound"))
        self.assertEqual(engine_binding_errors(bound, {"_series": {}}, True), ([], "unbound"))
        merged = {"_series": {"nvidia_engine_binding": "bound"}}
        self.assertEqual(engine_binding_errors(bound, merged, False), ([], "bound"))


if __name__ == "__main__":
    unittest.main()
