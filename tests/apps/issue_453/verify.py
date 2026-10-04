#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Fail closed on tensor metadata, ROI detections and the infer input path."""
import json
import sys
from pathlib import Path


def verify(manifest, evidence):
    if evidence.get("eos") is not True or evidence.get("app_exit_code") != 0:
        raise ValueError("unmodified sample did not reach clean EOS")
    if evidence.get("tensor_meta_seen") is not True:
        raise ValueError("preprocess tensor metadata missing")
    if evidence.get("tensor_shape") != manifest["tensor_shape"]:
        raise ValueError("preprocess tensor shape mismatch")
    if evidence.get("tensor_name") != manifest["tensor_name"]:
        raise ValueError("preprocess tensor name mismatch")
    if evidence.get("infer_input_tensor_meta") is not True or evidence.get("infer_consumed_preprocess_meta") is not True:
        raise ValueError("nvinfer did not consume input-tensor-meta")
    if evidence.get("inside_detections", 0) < manifest["minimum_inside_detections"]:
        raise ValueError("inside ROI detections below minimum")
    if evidence.get("outside_detections") != manifest["max_outside_detections"]:
        raise ValueError("outside ROI detections present")
    if evidence.get("input_sha256") != manifest["input_sha256"]:
        raise ValueError("fixture input hashes mismatch")
    if evidence.get("model_sha256") != manifest["model_sha256"] or not evidence.get("model_sha256"):
        raise ValueError("required model hash missing or changed")


if __name__ == "__main__":
    try:
        verify(json.loads(Path(sys.argv[1]).read_text()), json.loads(Path(sys.argv[2]).read_text()))
    except (IndexError, OSError, ValueError, TypeError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
    print("PASS: preprocess app input-tensor-meta and ROI contract")
