"""CPU contract tests for the action-recognition metadata capture boundary."""

import importlib.util
import json
import os
import pathlib
import subprocess
import tempfile
import unittest
from types import SimpleNamespace
from unittest import mock

MODULE = pathlib.Path(__file__).with_name("capture.py")
SPEC = importlib.util.spec_from_file_location("action_tensor_evidence_capture", MODULE)
capture = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(capture)


def valid_events():
    return [
        {"kind": "start", "pid": 4162, "nonce": "run-4162"},
        {
            "kind": "buffer",
            "pid": 4162,
            "nonce": "run-4162",
            "caps": "video/x-raw(memory:NVMM),format=NV12",
            "gpu_id": 0,
            "shape": [4, 3, 32, 224, 224],
            "rois": [
                {"source_id": i, "roi_id": i, "frame_num": 31, "label": "walk"} for i in range(4)
            ],
        },
        {"kind": "bus", "pid": 4162, "nonce": "run-4162", "message": "eos"},
    ]


class CaptureContract(unittest.TestCase):
    def validate(self, events, *, exit_code=0, nonce="run-4162", pid=4162):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "trace.jsonl"
            path.write_text("".join(json.dumps(e) + "\n" for e in events))
            return capture.validate_capture(path, nonce=nonce, pid=pid, exit_code=exit_code)

    def test_non_object_first_event_is_rejected(self):
        for value in (None, [], 42, "start"):
            with self.subTest(value=value), self.assertRaises(capture.EvidenceError):
                self.validate([value, *valid_events()[1:]])

    def test_trace_links_are_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            original = pathlib.Path(directory) / "original"
            original.write_text("".join(json.dumps(e) + "\n" for e in valid_events()))
            for kind in ("symlink", "hardlink"):
                alias = pathlib.Path(directory) / kind
                if kind == "symlink":
                    alias.symlink_to(original)
                else:
                    os.link(original, alias)
                with self.subTest(kind=kind), self.assertRaises(capture.EvidenceError):
                    capture.validate_capture(alias, nonce="run-4162", pid=4162, exit_code=0)

    def test_trace_growth_after_initial_stat_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "trace"
            body = "".join(json.dumps(e) + "\n" for e in valid_events())
            path.write_text(body)
            original_fstat = os.fstat
            calls = 0

            def growing_fstat(fd):
                nonlocal calls
                calls += 1
                result = original_fstat(fd)
                if calls == 1:
                    with path.open("a") as output:
                        output.write(" " * 1024)
                return result

            with (
                mock.patch.object(capture, "MAX_TRACE_BYTES", len(body.encode())),
                mock.patch.object(capture.os, "fstat", side_effect=growing_fstat),
                self.assertRaises(capture.EvidenceError),
            ):
                capture.validate_capture(path, nonce="run-4162", pid=4162, exit_code=0)

    def test_trace_replaced_during_read_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "trace"
            body = "".join(json.dumps(e) + "\n" for e in valid_events())
            path.write_text(body)
            original_fstat = os.fstat
            calls = 0

            def replacing_fstat(fd):
                nonlocal calls
                calls += 1
                result = original_fstat(fd)
                if calls == 2:
                    replacement = path.with_suffix(".new")
                    replacement.write_text(body)
                    replacement.replace(path)
                return result

            with mock.patch.object(capture.os, "fstat", side_effect=replacing_fstat):
                with self.assertRaises(capture.EvidenceError):
                    capture.validate_capture(path, nonce="run-4162", pid=4162, exit_code=0)

    def test_artifact_changed_during_child_is_not_published(self):
        changes = (None, "binary", "config", "preprocess_config", "infer_config",
                   "custom_library", "model", "probe_library", "clip")
        for changed in changes:
            with self.subTest(changed=changed):
                self.check_child_artifacts(changed)

    def check_child_artifacts(self, changed):
        with tempfile.TemporaryDirectory() as directory:
            root = pathlib.Path(directory)
            names = ("binary", "config", "preprocess_config", "infer_config",
                     "custom_library", "model", "probe_library")
            args = SimpleNamespace(**{name: root / name for name in names})
            for name in names:
                getattr(args, name).write_bytes(name.encode())
            args.clips = [root / f"clip{i}" for i in range(4)]
            for clip in args.clips:
                clip.write_bytes(b"clip")
            args.clip_sha256 = [capture._sha256(p) for p in args.clips]
            args.model_sha256 = capture._sha256(args.model)
            args.output = root / "evidence.json"
            args.device, args.backend, args.timeout = "declared", "declared", 1

            def fake_child(command, **kwargs):
                # Only a launcher unit fixture: no executable or device runs.
                events = valid_events()
                for event in events:
                    event["nonce"] = kwargs["env"]["ACTION_TENSOR_EVIDENCE_NONCE"]
                pathlib.Path(kwargs["env"]["ACTION_TENSOR_EVIDENCE_TRACE"]).write_text(
                    "".join(json.dumps(e) + "\n" for e in events)
                )
                if changed:
                    target = args.clips[0] if changed == "clip" else getattr(args, changed)
                    target.write_bytes(b"changed during child")
                return SimpleNamespace(pid=4162, returncode=0, communicate=lambda **_: (None, ""))

            with (
                mock.patch.object(capture, "_check_bundle"),
                mock.patch.object(capture.subprocess, "Popen", side_effect=fake_child),
            ):
                if changed:
                    with self.assertRaises(capture.EvidenceError):
                        capture.run(args)
                else:
                    self.assertEqual(capture.run(args), args.output)
            self.assertEqual(args.output.exists(), changed is None)

    def test_four_roi_result_with_real_bus_eos(self):
        evidence = self.validate(valid_events())
        self.assertEqual(evidence["tensor_shape"], [4, 3, 32, 224, 224])
        self.assertEqual({r["source_id"] for r in evidence["results"]}, set(range(4)))
        self.assertEqual(evidence["events"][-1]["message"], "eos")

    def test_wrong_rank_and_shape_are_rejected(self):
        for shape in ([4, 3, 224, 224], [4, 3, 31, 224, 224]):
            with self.subTest(shape=shape):
                events = valid_events()
                events[1]["shape"] = shape
                with self.assertRaises(capture.EvidenceError):
                    self.validate(events)

    def test_missing_device_id_is_rejected(self):
        events = valid_events()
        del events[1]["gpu_id"]
        with self.assertRaises(capture.EvidenceError):
            self.validate(events)

    def test_result_before_first_valid_frame_is_rejected(self):
        events = valid_events()
        events[1]["rois"][0]["frame_num"] = 30
        with self.assertRaises(capture.EvidenceError):
            self.validate(events)

    def test_missing_roi_or_label_is_rejected(self):
        for mutate in (
            lambda e: e[1]["rois"].pop(),
            lambda e: e[1]["rois"][2].update(label=""),
        ):
            events = valid_events()
            mutate(events)
            with self.assertRaises(capture.EvidenceError):
                self.validate(events)

    def test_mismatched_source_and_frame_are_rejected(self):
        for mutate in (
            lambda e: e[1]["rois"][1].update(source_id=0),
            lambda e: e[1]["rois"][1].update(frame_num=32),
        ):
            events = valid_events()
            mutate(events)
            with self.assertRaises(capture.EvidenceError):
                self.validate(events)

    def test_missing_direct_eos_is_rejected(self):
        with self.assertRaises(capture.EvidenceError):
            self.validate(valid_events()[:-1])

    def test_nonzero_process_exit_is_rejected(self):
        with self.assertRaises(capture.EvidenceError):
            self.validate(valid_events(), exit_code=1)

    def test_stale_or_forged_process_trace_is_rejected(self):
        events = valid_events()
        events[1]["nonce"] = "copied-from-another-run"
        with self.assertRaises(capture.EvidenceError):
            self.validate(events)
        with self.assertRaises(capture.EvidenceError):
            self.validate(valid_events(), pid=9999)
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "old-trace.jsonl"
            path.write_text("".join(json.dumps(e) + "\n" for e in valid_events()))
            with self.assertRaises(capture.EvidenceError):
                capture.validate_capture(
                    path,
                    nonce="run-4162",
                    pid=4162,
                    exit_code=0,
                    started_ns=path.stat().st_mtime_ns + 1,
                )

    def test_per_source_sequence_must_advance(self):
        events = valid_events()
        next_result = json.loads(json.dumps(events[1]))
        next_result["rois"][0]["frame_num"] = 31
        events.insert(2, next_result)
        with self.assertRaises(capture.EvidenceError):
            self.validate(events)

    @unittest.skipUnless(os.getenv("ACTION_TENSOR_EVIDENCE_FIXTURE"), "CMake probe fixture unavailable")
    def test_probe_reads_public_metadata_and_direct_bus_message(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "probe.jsonl"
            nonce = "cpu-fixture-nonce"
            env = os.environ.copy()
            env.update(
                {
                    "LD_PRELOAD": os.environ["ACTION_TENSOR_EVIDENCE_PROBE"],
                    "ACTION_TENSOR_EVIDENCE_TRACE": str(path),
                    "ACTION_TENSOR_EVIDENCE_NONCE": nonce,
                }
            )
            process = subprocess.Popen([os.environ["ACTION_TENSOR_EVIDENCE_FIXTURE"]], env=env)
            self.assertEqual(process.wait(timeout=10), 0)
            result = capture.validate_capture(
                path,
                nonce=nonce,
                pid=process.pid,
                exit_code=process.returncode,
            )
            self.assertEqual(len(result["results"]), 4)


if __name__ == "__main__":
    unittest.main()
