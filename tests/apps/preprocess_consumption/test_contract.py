#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""CPU contract for preprocess tensor consumption. Invalid evidence must fail. No GPU."""
import copy
import json
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import verify_evidence as ve


def manifest():
    return {
        "tensor_shape": [8, 3, 544, 960],
        "tensor_name": "input_1:0",
        "preprocess_unique_id": 5,
        "target_gie_id": 1,
        "box_tolerance_px": 2.0,
        "rois": {0: [[300, 200, 700, 800]]},
        "expected_sources": [0],
        "minimum_inside_detections": 1,
        "max_outside_detections": 0,
        "input_sha256": {"a.mp4": "abc"},
        "model_sha256": "def",
        "config_sha256": "cfg",
    }


def evidence():
    box = {
        "source_id": 0,
        "class_id": 0,
        "confidence": 0.9,
        "left": 610.0,
        "top": 560.0,
        "width": 80.0,
        "height": 80.0,
    }
    rec = {
        "source_id": 0,
        "frame_num": 1,
        "pts": 0,
        "producer_id": 5,
        "target_gie_id": 1,
        "tensor_name": "input_1:0",
        "tensor_shape": [8, 3, 544, 960],
        "roi": [300.0, 200.0, 700.0, 800.0],
        "input_tensor_meta": True,
        "prepared_slice_hash": "aa",
        "consumed_slice_hash": "aa",
        "batch_hash": "bb",
        "custom_batch_hash": "bb",
        "boxes": [box],
    }
    return {
        "eos": True,
        "app_exit_code": 0,
        "tensor_meta_seen": True,
        "tensor_shape": [8, 3, 544, 960],
        "tensor_name": "input_1:0",
        "infer_input_tensor_meta": True,
        "infer_consumed_preprocess_meta": True,
        "inside_detections": 1,
        "outside_detections": 0,
        "input_sha256": {"a.mp4": "abc"},
        "model_sha256": "def",
        "producer_id": 5,
        "target_gie_id": 1,
        "records": [rec],
        "consumption": {
            "boundary": "runtime-hash",
            "slice_hash": "aa",
            "prepared_slice_hash": "aa",
        },
        "header": {"device": "cpu-fixture", "config_sha256": "cfg"},
        "trailer": {"eos_sources": [0], "errors": 0, "drops": 0},
    }


def expect_fail(man, ev, needle):
    try:
        ve.verify(man, ev)
    except ValueError as exc:
        if needle not in str(exc):
            raise SystemExit(f"error {exc!r} does not mention {needle!r}")
        return
    raise SystemExit(f"invalid evidence accepted ({needle})")


def test_assemble_roundtrip():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        media = root / "a.mp4"
        model = root / "m.onnx"
        cfg = root / "config_preprocess.txt"
        infer = root / "config_infer.txt"
        custom = root / "lib.so"
        for path, text in (
            (media, b"media"),
            (model, b"model"),
            (cfg, b"pre"),
            (infer, b"inf"),
            (custom, b"so"),
        ):
            path.write_bytes(text)
        prepared = {
            "kind": "prepared",
            "producer_id": 5,
            "targets": "1",
            "tensor_name": "input_1:0",
            "shape": "8;3;544;960",
            "source_id": 0,
            "frame_num": 1,
            "pts": 0,
            "roi": [300.0, 200.0, 700.0, 800.0],
            "slice_hash": "aa",
            "batch_hash": "bb",
        }
        consumed = {
            "kind": "consumed",
            "gie_id": 1,
            "input_tensor_meta": 1,
            "tensor_name": "input_1:0",
            "shape": "8;3;544;960",
            "source_id": 0,
            "frame_num": 1,
            "pts": 0,
            "roi": [300.0, 200.0, 700.0, 800.0],
            "slice_hash": "aa",
            "boxes": [
                {
                    "source_id": 0,
                    "class_id": 0,
                    "confidence": 0.9,
                    "left": 610.0,
                    "top": 560.0,
                    "width": 80.0,
                    "height": 80.0,
                }
            ],
        }
        custom_row = {"kind": "custom", "batch_hash": "bb", "n": 8, "c": 3, "h": 544, "w": 960}
        jsonl = root / "ev.jsonl"
        jsonl.write_text(
            "\n".join(json.dumps(row) for row in (custom_row, prepared, consumed)) + "\n"
        )
        man = manifest()
        ev = ve.assemble(
            jsonl,
            "End of stream\n",
            "",
            0,
            man,
            {
                "media": [media],
                "model": model,
                "preprocess_config": cfg,
                "infer_config": infer,
                "custom_lib": custom,
            },
            "cpu-fixture\n",
        )
        man["input_sha256"] = ev["input_sha256"]
        man["model_sha256"] = ev["model_sha256"]
        man["config_sha256"] = ev["header"]["config_sha256"]
        ve.verify(man, ev, require_device=False)


def test_negatives():
    man = manifest()
    base = evidence()
    ve.verify(man, base, require_device=False)

    cases = []

    ev = copy.deepcopy(base)
    ev["infer_consumed_preprocess_meta"] = False
    ev["records"][0]["consumed_slice_hash"] = "ordinary"
    ev["consumption"]["slice_hash"] = "ordinary"
    cases.append((ev, "did not consume"))

    ev = copy.deepcopy(base)
    ev["tensor_name"] = "images"
    ev["records"][0]["tensor_name"] = "images"
    cases.append((ev, "tensor name"))

    ev = copy.deepcopy(base)
    ev["tensor_shape"] = [1, 3, 640, 640]
    ev["records"][0]["tensor_shape"] = [1, 3, 640, 640]
    cases.append((ev, "shape"))

    ev = copy.deepcopy(base)
    ev["producer_id"] = 9
    ev["records"][0]["producer_id"] = 9
    cases.append((ev, "producer"))

    ev = copy.deepcopy(base)
    ev["target_gie_id"] = 4
    ev["records"][0]["target_gie_id"] = 4
    cases.append((ev, "target GIE"))

    ev = copy.deepcopy(base)
    ev["records"][0]["boxes"][0]["source_id"] = 3
    cases.append((ev, "detection source"))

    ev = copy.deepcopy(base)
    ev["records"][0]["boxes"][0]["left"] = 0
    ev["records"][0]["boxes"][0]["top"] = 0
    ev["outside_detections"] = 1
    cases.append((ev, "outside ROI"))

    ev = copy.deepcopy(base)
    ev["eos"] = False
    ev["app_exit_code"] = 1
    cases.append((ev, "clean EOS"))

    ev = copy.deepcopy(base)
    ev["trailer"]["eos_sources"] = []
    cases.append((ev, "per-source EOS"))

    ev = copy.deepcopy(base)
    ev["consumption"] = {"consumed": True}
    cases.append((ev, "forged or absent"))

    ev = copy.deepcopy(base)
    ev["consumption"] = None
    cases.append((ev, "forged or absent"))

    ev = copy.deepcopy(base)
    ev["records"][0]["prepared_slice_hash"] = "nope"
    ev["consumption"]["prepared_slice_hash"] = "nope"
    cases.append((ev, "does not match"))

    for ev, needle in cases:
        expect_fail(man, ev, needle)


def test_roi_preprocess_if_present():
    path = Path(__file__).resolve().parents[1] / "roi_preprocess" / "verify.py"
    if not path.exists():
        print("roi_preprocess verify.py absent on this branch; this verifier is the gate")
        return
    import importlib.util

    spec = importlib.util.spec_from_file_location("roi_preprocess_verify", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    if not hasattr(mod, "verify"):
        raise SystemExit("roi_preprocess verify.py has no verify()")
    print("roi_preprocess verify.py present")


def main():
    test_negatives()
    test_assemble_roundtrip()
    test_roi_preprocess_if_present()
    print("contract-ok")


if __name__ == "__main__":
    main()
