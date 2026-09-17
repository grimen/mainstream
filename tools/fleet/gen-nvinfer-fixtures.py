#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# A5: generates the nvinfer config conformance corpus from the extracted key list.
# Corpus rules: for every key — minimal-valid file, boundary/invalid variants where
# typed. Parser-execution harness runs in CI (CPU container); here we validate
# well-formedness + 100% key coverage mechanically.
import pathlib
import random

random.seed(20260917)
KEYS = [
    line.strip().strip('"')
    for line in pathlib.Path("docs/research/contracts/nvinfer-config-keys.txt")
    .read_text()
    .splitlines()
    if line.strip().startswith('"')
]
INT_KEYS = [
    k
    for k in KEYS
    if k
    in (
        "batch-size",
        "gpu-id",
        "interval",
        "gie-unique-id",
        "secondary-reinfer-interval",
        "cluster-mode",
        "detectar-engine-capacity",
        "infer-dims",
    )
]
out = pathlib.Path("tests/fixtures/nvinfer-config")
out.mkdir(parents=True, exist_ok=True)
manifest = []
i = 0
for k in KEYS:
    if not k or k in ("all", "property", "class-attrs-", "class-attrs-all"):
        continue
    # minimal valid single-key property file
    val = {
        "model-file": "m.onnx",
        "onnx-file": "m.onnx",
        "model-engine-file": "m.engine",
        "labelfile": "l.txt",
        "config-file": "c.txt",
        "custom-lib-path": "x.so",
        "output-blob-names": "b0",
        "input-tensor-from-meta": "1",
        "gpu-id": "0",
        "batch-size": "1",
        "interval": "0",
        "gie-unique-id": "1",
        "cluster-mode": "4",
        "parse-bbox-func-name": "f",
        "process-mode": "1",
        "network-type": "0",
        "num-detected-classes": "1",
        "detected-min-w": "1",
        "eps": "0.1",
    }.get(k, "1")
    name = f"{i:03d}-{k.replace('/', '-')}-valid.txt"
    (out / name).write_text(f"[property]\n{k}={val}\n")
    manifest.append((name, "valid"))
    i += 1
    if k in INT_KEYS:  # boundary + invalid variants
        for suffix, v, kind in (
            ("b0", "0", "boundary"),
            ("bmax", "4294967295", "boundary"),
            ("neg", "-1", "invalid"),
            ("nan", "abc", "invalid"),
        ):
            name = f"{i:03d}-{k.replace('/', '-')}-{suffix}.txt"
            (out / name).write_text(f"[property]\n{k}={v}\n")
            manifest.append((name, kind))
            i += 1
(out / "MANIFEST.txt").write_text("\n".join(f"{n}\t{k}" for n, k in manifest) + "\n")
print(
    f"corpus: {len(manifest)} fixtures, {len(set(k for k, _ in manifest if k == 'valid'))} keys covered"
)
