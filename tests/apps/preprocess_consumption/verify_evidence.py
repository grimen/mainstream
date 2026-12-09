#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Acceptance gate for preprocess tensor consumption.

Flat fields match the ROI preprocess ingestion check (EOS, tensor name/shape, input-tensor-meta
consumption, inside/outside counts, file hashes). Records add the producer, target,
per-source frame, ROI, and the runtime hash that ties the custom library's tensor
to the buffer nvinfer ran. A consumed=true flag with no matching hash fails.
"""
import hashlib
import json
from pathlib import Path


def _sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _center_inside(box, roi, tol):
    cx = box["left"] + box["width"] / 2.0
    cy = box["top"] + box["height"] / 2.0
    left, top, width, height = roi
    return (left - tol) <= cx <= (left + width + tol) and (top - tol) <= cy <= (top + height + tol)


def _roi_close(got, want, tol):
    return all(abs(float(a) - float(b)) <= tol for a, b in zip(got, want))


def assemble(jsonl_path, stdout, stderr, returncode, manifest, files, device_line):
    prepared = []
    consumed = []
    custom_hashes = set()
    for line in Path(jsonl_path).read_text().splitlines():
        if not line.strip():
            continue
        row = json.loads(line)
        kind = row.get("kind")
        if kind == "prepared":
            prepared.append(row)
        elif kind == "consumed":
            consumed.append(row)
        elif kind == "custom":
            custom_hashes.add(row.get("batch_hash"))
    by_key = {}
    for row in prepared:
        key = (row["source_id"], row["frame_num"], tuple(row["roi"]))
        by_key[key] = row
    records = []
    for row in consumed:
        key = (row["source_id"], row["frame_num"], tuple(row["roi"]))
        prep = by_key.get(key)
        if prep is None:
            raise ValueError(f"consumed tensor has no prepared partner: {key}")
        records.append({
            "source_id": row["source_id"],
            "frame_num": row["frame_num"],
            "pts": row["pts"],
            "producer_id": prep["producer_id"],
            "target_gie_id": row["gie_id"],
            "tensor_name": row["tensor_name"],
            "tensor_shape": [int(p) for p in row["shape"].split(";") if p != ""],
            "prepared_shape": prep["shape"],
            "roi": row["roi"],
            "input_tensor_meta": row["input_tensor_meta"] == 1,
            "prepared_slice_hash": prep["slice_hash"],
            "consumed_slice_hash": row["slice_hash"],
            "batch_hash": prep["batch_hash"],
            "custom_batch_hash": prep["batch_hash"] if prep["batch_hash"] in custom_hashes else "",
            "boxes": row["boxes"],
        })
    inside = outside = 0
    tol = manifest["box_tolerance_px"]
    for rec in records:
        rois = manifest["rois"][rec["source_id"]]
        for box in rec["boxes"]:
            hit = any(_center_inside(box, roi, tol) for roi in rois)
            if hit:
                inside += 1
            else:
                outside += 1
    sources = sorted({rec["source_id"] for rec in records})
    clean = returncode == 0 and "End of stream" in stdout and "ERROR from element" not in stderr
    evidence = {
        "eos": clean,
        "app_exit_code": returncode,
        "tensor_meta_seen": bool(prepared),
        "tensor_shape": manifest["tensor_shape"],
        "tensor_name": prepared[0]["tensor_name"] if prepared else "",
        "infer_input_tensor_meta": bool(records) and all(r["input_tensor_meta"] for r in records),
        "infer_consumed_preprocess_meta": bool(records) and all(
            r["prepared_slice_hash"] and r["prepared_slice_hash"] == r["consumed_slice_hash"]
            and r["custom_batch_hash"] == r["batch_hash"] for r in records),
        "inside_detections": inside,
        "outside_detections": outside,
        "input_sha256": {Path(p).name: _sha256(p) for p in files["media"]},
        "model_sha256": _sha256(files["model"]),
        "producer_id": prepared[0]["producer_id"] if prepared else None,
        "target_gie_id": records[0]["target_gie_id"] if records else None,
        "records": records,
        "consumption": {
            "boundary": "runtime-hash",
            "slice_hash": records[0]["consumed_slice_hash"] if records else "",
            "prepared_slice_hash": records[0]["prepared_slice_hash"] if records else "",
        },
        "header": {
            "device": device_line.strip(),
            "probe_version": "643.1",
            "config_sha256": _sha256(files["preprocess_config"]),
            "infer_sha256": _sha256(files["infer_config"]),
            "model_sha256": _sha256(files["model"]),
            "custom_lib_sha256": _sha256(files["custom_lib"]),
            "media_sha256": {Path(p).name: _sha256(p) for p in files["media"]},
        },
        "trailer": {
            "eos_sources": sources if clean else [],
            "errors": 0 if clean else 1,
            "drops": 0,
        },
        "expected_sources": manifest["expected_sources"],
    }
    if prepared:
        evidence["tensor_shape"] = [int(p) for p in prepared[0]["shape"].split(";") if p != ""]
    return evidence


def verify(manifest, evidence, require_device=False):
    if evidence.get("eos") is not True or evidence.get("app_exit_code") != 0:
        raise ValueError("unmodified sample did not reach clean EOS")
    if evidence.get("tensor_meta_seen") is not True:
        raise ValueError("preprocess tensor metadata missing")
    if evidence.get("tensor_shape") != manifest["tensor_shape"]:
        raise ValueError("preprocess tensor shape mismatch")
    if evidence.get("tensor_name") != manifest["tensor_name"]:
        raise ValueError("preprocess tensor name mismatch")
    if evidence.get("producer_id") != manifest["preprocess_unique_id"]:
        raise ValueError("preprocess producer id mismatch")
    if evidence.get("target_gie_id") != manifest["target_gie_id"]:
        raise ValueError("target GIE id mismatch")
    if evidence.get("infer_input_tensor_meta") is not True or evidence.get("infer_consumed_preprocess_meta") is not True:
        raise ValueError("nvinfer did not consume input-tensor-meta")
    consumption = evidence.get("consumption")
    if not isinstance(consumption, dict) or consumption.get("boundary") != "runtime-hash":
        raise ValueError("forged or absent consumption evidence")
    if not consumption.get("slice_hash") or consumption.get("slice_hash") != consumption.get("prepared_slice_hash"):
        raise ValueError("consumed tensor hash does not match the prepared tensor")
    records = evidence.get("records")
    if not isinstance(records, list) or not records:
        raise ValueError("per-source tensor records missing")
    seen = set()
    tol = manifest["box_tolerance_px"]
    for rec in records:
        if rec.get("producer_id") != manifest["preprocess_unique_id"]:
            raise ValueError("record producer id mismatch")
        if rec.get("target_gie_id") != manifest["target_gie_id"]:
            raise ValueError("record target GIE id mismatch")
        if rec.get("tensor_name") != manifest["tensor_name"]:
            raise ValueError("record tensor name mismatch")
        if rec.get("tensor_shape") != manifest["tensor_shape"]:
            raise ValueError("record tensor shape mismatch")
        if rec.get("input_tensor_meta") is not True:
            raise ValueError("record was not input-tensor-meta inference")
        if rec.get("prepared_slice_hash") != rec.get("consumed_slice_hash") or not rec.get("custom_batch_hash"):
            raise ValueError("record tensor identity was not consumed")
        if rec.get("custom_batch_hash") != rec.get("batch_hash"):
            raise ValueError("custom library batch hash does not match the attached tensor")
        rois = manifest["rois"][rec["source_id"]]
        if not any(_roi_close(rec["roi"], roi, tol) for roi in rois):
            raise ValueError("record ROI is not one of the configured ROIs")
        for box in rec["boxes"]:
            if box.get("source_id") != rec["source_id"]:
                raise ValueError("detection source id does not match the tensor source")
        seen.add(rec["source_id"])
    missing = [s for s in manifest["expected_sources"] if s not in seen]
    if missing:
        raise ValueError(f"missing source records: {missing}")
    if evidence.get("inside_detections", 0) < manifest["minimum_inside_detections"]:
        raise ValueError("inside ROI detections below minimum")
    if evidence.get("outside_detections") != manifest["max_outside_detections"]:
        raise ValueError("outside ROI detections present")
    if evidence.get("input_sha256") != manifest["input_sha256"]:
        raise ValueError("fixture input hashes mismatch")
    if evidence.get("model_sha256") != manifest["model_sha256"] or not evidence.get("model_sha256"):
        raise ValueError("required model hash missing or changed")
    header = evidence.get("header") or {}
    if header.get("config_sha256") != manifest.get("config_sha256", header.get("config_sha256")):
        raise ValueError("preprocess config hash mismatch")
    if "infer_sha256" in manifest and header.get("infer_sha256") != manifest["infer_sha256"]:
        raise ValueError("infer config hash mismatch")
    if "custom_lib_sha256" in manifest and header.get("custom_lib_sha256") != manifest["custom_lib_sha256"]:
        raise ValueError("custom library hash mismatch")
    trailer = evidence.get("trailer") or {}
    if trailer.get("errors"):
        raise ValueError("probe reported errors")
    if sorted(trailer.get("eos_sources") or []) != sorted(manifest["expected_sources"]):
        raise ValueError("missing per-source EOS")
    if require_device:
        device = header.get("device") or ""
        if "7900" not in device and "gfx1100" not in device:
            raise ValueError("AMD dGPU identity missing")
    return True
