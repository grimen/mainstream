"""Contract for the ensemble stream-id and inference-count join.

The fixture calls ensemble_observe, the same function the nvinferserver
ensemble uses before it prints a joined result. Expected fields are the
inputs, not a second join.
"""

from __future__ import annotations

import json
import os
import pathlib
import subprocess
import tempfile
import time
import unittest


class EvidenceError(ValueError):
    pass


def _fixture() -> str:
    path = os.environ.get("ENSEMBLE_JOIN_COUNT_FIXTURE")
    if not path:
        raise AssertionError("ENSEMBLE_JOIN_COUNT_FIXTURE is not set")
    return path


def observe(lines: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [_fixture()],
        input="".join(line + "\n" for line in lines),
        text=True,
        capture_output=True,
        check=False,
    )


def records(stdout: str) -> list[dict]:
    rows = []
    for line in stdout.splitlines():
        if line:
            rows.append(json.loads(line))
    return rows


def validate_evidence(path: pathlib.Path, *, nonce: str, pid: int, started_ns: int | None = None):
    """Accept a JSONL trace of joined results followed by bus EOS."""
    file_stat = path.stat()
    if started_ns is not None and file_stat.st_mtime_ns < started_ns:
        raise EvidenceError("stale observation")
    try:
        events = [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines() if line]
    except json.JSONDecodeError as error:
        raise EvidenceError("malformed observation") from error
    if not events:
        raise EvidenceError("empty observation")
    joined = []
    bus_at = None
    run_id = None
    for index, event in enumerate(events):
        if not isinstance(event, dict):
            raise EvidenceError("malformed observation")
        kind = event.get("kind")
        if kind == "joined":
            if bus_at is not None:
                raise EvidenceError("joined result after terminal bus event")
            if event.get("pid") != pid or event.get("nonce") != nonce:
                raise EvidenceError("provenance does not match the run")
            for key in ("run_id", "batch_id", "index", "stream_id", "inference_count"):
                if type(event.get(key)) is not int:
                    raise EvidenceError(f"missing {key}")
            label = event.get("label")
            if not isinstance(label, str) or not label.strip():
                raise EvidenceError("missing classifier label")
            if run_id is None:
                run_id = event["run_id"]
            elif event["run_id"] != run_id:
                raise EvidenceError("run identity changed")
            joined.append(event)
        elif kind == "bus":
            if event.get("message") == "error":
                raise EvidenceError("bus error")
            if event.get("message") != "eos" or bus_at is not None:
                raise EvidenceError("unexpected terminal bus event")
            bus_at = index
        else:
            raise EvidenceError(f"unexpected event {kind}")
    if not joined or bus_at != len(events) - 1:
        raise EvidenceError("missing joined results or bus EOS")
    # Secondary mode batches every object, so a frame with several objects
    # repeats its stream id in one batch (gstnvinferserver_impl.cpp
    # addBatchOptions). The recommended.cc backend counts every request of the
    # batch before it answers, so those objects share one count; across
    # batches a stream's count advances.
    per_stream: dict[int, dict[int, set[int]]] = {}
    for event in joined:
        per_stream.setdefault(event["stream_id"], {}).setdefault(event["batch_id"], set()).add(
            event["inference_count"]
        )
    if len(per_stream) < 1:
        raise EvidenceError("no stream")
    for stream_id, batches in per_stream.items():
        counts = []
        for batch_id in sorted(batches):
            if len(batches[batch_id]) != 1:
                raise EvidenceError(f"stream {stream_id} has two counts in batch {batch_id}")
            counts.append(next(iter(batches[batch_id])))
        if any(counts[i] <= counts[i - 1] for i in range(1, len(counts))):
            raise EvidenceError(f"stream {stream_id} count did not advance independently")
    return joined


class JoinContract(unittest.TestCase):
    def test_exact_pair_does_not_swap_streams(self):
        done = observe(["batch 0 streams 7,9 counts 3,8 labels coupe;sedan"])
        self.assertEqual(done.returncode, 0, done.stderr)
        rows = records(done.stdout)
        self.assertEqual(
            [
                (row["stream_id"], row["inference_count"], row["label"], row["index"])
                for row in rows
            ],
            [(7, 3, "coupe", 0), (9, 8, "sedan", 1)],
        )
        self.assertEqual({row["batch_id"] for row in rows}, {0})
        self.assertEqual({row["run_id"] for row in rows}, {42})

    def test_interleaved_streams_keep_independent_counts_when_reordered(self):
        done = observe(
            [
                "batch 1 streams 2,1 counts 6,2 labels van;bus",
                "batch 0 streams 1,2 counts 1,5 labels bus;van",
            ]
        )
        self.assertEqual(done.returncode, 0, done.stderr)
        rows = records(done.stdout)
        ordered = sorted(rows, key=lambda row: (row["batch_id"], row["index"]))
        by_stream: dict[int, list[int]] = {}
        for row in ordered:
            by_stream.setdefault(row["stream_id"], []).append(row["inference_count"])
        self.assertEqual(by_stream[1], [1, 2])
        self.assertEqual(by_stream[2], [5, 6])

    def test_objects_of_one_stream_each_keep_their_result(self):
        done = observe(["batch 0 streams 4,4,5 counts 2,2,1 labels a;b;c"])
        self.assertEqual(done.returncode, 0, done.stderr)
        rows = records(done.stdout)
        self.assertEqual(
            [
                (row["stream_id"], row["inference_count"], row["label"], row["index"])
                for row in rows
            ],
            [(4, 2, "a", 0), (4, 2, "b", 1), (5, 1, "c", 2)],
        )

    def test_evidence_accepts_objects_of_one_stream_in_a_batch(self):
        done = observe(
            [
                "batch 0 run 7 nonce amd streams 1,1 counts 2,2 labels audi;bmw",
                "batch 1 run 7 nonce amd streams 1 counts 3 labels audi",
            ]
        )
        self.assertEqual(done.returncode, 0, done.stderr)
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "trace.jsonl"
            path.write_text(done.stdout + '{"kind":"bus","message":"eos"}\n', encoding="utf-8")
            joined = validate_evidence(path, nonce="amd", pid=99)
        self.assertEqual(len(joined), 3)

    def test_two_counts_for_one_stream_in_a_batch_rejected(self):
        body = "\n".join(
            [
                '{"kind":"joined","pid":99,"nonce":"amd","run_id":7,"batch_id":0,"index":0,"stream_id":1,"inference_count":1,"label":"audi"}',
                '{"kind":"joined","pid":99,"nonce":"amd","run_id":7,"batch_id":0,"index":1,"stream_id":1,"inference_count":2,"label":"audi"}',
                '{"kind":"bus","message":"eos"}',
            ]
        )
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "trace.jsonl"
            path.write_text(body + "\n", encoding="utf-8")
            with self.assertRaisesRegex(EvidenceError, "two counts"):
                validate_evidence(path, nonce="amd", pid=99)

    def test_length_mismatch(self):
        done = observe(["batch 0 streams 4,5 counts 1 labels a;b"])
        self.assertEqual(done.returncode, 2)
        self.assertIn("JOIN_ERROR 2", done.stderr)

    def test_absent_arrays(self):
        done = observe(["batch 0 streams - counts - labels -"])
        self.assertEqual(done.returncode, 2)
        self.assertIn("JOIN_ERROR 1", done.stderr)

    def test_good_trace_accepts_labels_and_eos(self):
        done = observe(
            [
                "batch 0 run 7 nonce amd streams 1,2 counts 1,10 labels audi;suv",
                "batch 1 run 7 nonce amd streams 2,1 counts 11,2 labels suv;audi",
            ]
        )
        self.assertEqual(done.returncode, 0, done.stderr)
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "trace.jsonl"
            path.write_text(done.stdout + '{"kind":"bus","message":"eos"}\n', encoding="utf-8")
            joined = validate_evidence(path, nonce="amd", pid=99)
        self.assertEqual(len(joined), 4)

    def test_non_advancing_count_rejected(self):
        body = "\n".join(
            [
                '{"kind":"joined","pid":99,"nonce":"amd","run_id":7,"batch_id":0,"index":0,"stream_id":1,"inference_count":2,"label":"audi"}',
                '{"kind":"joined","pid":99,"nonce":"amd","run_id":7,"batch_id":1,"index":0,"stream_id":1,"inference_count":2,"label":"audi"}',
                '{"kind":"bus","message":"eos"}',
            ]
        )
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "trace.jsonl"
            path.write_text(body + "\n", encoding="utf-8")
            with self.assertRaises(EvidenceError):
                validate_evidence(path, nonce="amd", pid=99)

    def test_missing_label_and_missing_eos_rejected(self):
        labeled = '{"kind":"joined","pid":99,"nonce":"amd","run_id":7,"batch_id":0,"index":0,"stream_id":1,"inference_count":1,"label":""}'
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "trace.jsonl"
            path.write_text(labeled + '\n{"kind":"bus","message":"eos"}\n', encoding="utf-8")
            with self.assertRaisesRegex(EvidenceError, "label"):
                validate_evidence(path, nonce="amd", pid=99)
            path.write_text(labeled.replace('""', '"audi"') + "\n", encoding="utf-8")
            with self.assertRaisesRegex(EvidenceError, "EOS"):
                validate_evidence(path, nonce="amd", pid=99)

    def test_malformed_and_stale_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "trace.jsonl"
            path.write_text("{not json\n", encoding="utf-8")
            with self.assertRaisesRegex(EvidenceError, "malformed"):
                validate_evidence(path, nonce="amd", pid=99)
            future = time.time_ns() + 10**12
            path.write_text(
                '{"kind":"joined","pid":99,"nonce":"amd","run_id":7,"batch_id":0,"index":0,"stream_id":1,"inference_count":1,"label":"audi"}\n'
                '{"kind":"bus","message":"eos"}\n',
                encoding="utf-8",
            )
            with self.assertRaisesRegex(EvidenceError, "stale"):
                validate_evidence(path, nonce="amd", pid=99, started_ns=future)


if __name__ == "__main__":
    unittest.main()
