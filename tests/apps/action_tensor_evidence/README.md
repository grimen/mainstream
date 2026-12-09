# Action-recognition evidence capture

The launcher runs the unchanged `deepstream-3d-action-recognition -c <config>`
sample. Its test-owned preload library attaches a passive probe to the sample's
inference source pad and wraps the sample's GStreamer bus watch. The probe reads
`NvDsPreProcessTensorMeta`, `NvDsRoiMeta`, and classifier label metadata from
the batch, then records direct EOS/error messages in order. Stdout never supplies
tensor, ROI, label, or EOS evidence.

## CPU gate

```sh
cmake -S tests/apps/action_tensor_evidence -B /tmp/action-tensor-evidence-build -G Ninja
cmake --build /tmp/action-tensor-evidence-build
ctest --test-dir /tmp/action-tensor-evidence-build --output-on-failure -j1
```

This builds a CPU-only GStreamer fixture from the public metadata structures.
The fixture checks that the actual preload observer and the JSONL validator agree
on four ROI results and a direct bus EOS. It does not produce AMD acceptance
evidence.

## Deferred runtime invocation

After the pinned model, four configured clips, the GPU test window, and
the action-recognition verifier are available, invoke `capture.py` with the exact local bundle:

```sh
python3 tests/apps/action_tensor_evidence/capture.py \
  --binary /path/to/deepstream-3d-action-recognition \
  --config /path/to/deepstream_action_recognition_config.txt \
  --preprocess-config /path/to/config_preprocess_3d_custom.txt \
  --infer-config /path/to/config_infer_primary_3d_action.txt \
  --custom-library /path/to/libnvds_custom_sequence_preprocess.so \
  --model /path/to/resnet18_3d_rgb_hmdb5_32.onnx \
  --model-sha256 PINNED_MODEL_SHA256 \
  --clip /path/to/clip0.mov --clip-sha256 PINNED_CLIP0_SHA256 \
  --clip /path/to/clip1.mov --clip-sha256 PINNED_CLIP1_SHA256 \
  --clip /path/to/clip2.mov --clip-sha256 PINNED_CLIP2_SHA256 \
  --clip /path/to/clip3.mov --clip-sha256 PINNED_CLIP3_SHA256 \
  --probe-library /tmp/action-tensor-evidence-build/libaction_tensor_evidence_probe.so \
  --device AMD_DEVICE_DESCRIPTION --backend BACKEND_NAME \
  --output /path/to/fresh-action-tensor-evidence-evidence.json
```

The arguments must match the paths in the unmodified config bundle. Model and
clip hashes are mandatory. Existing output is refused. The resulting JSON binds
the binary, configs, library, clips, model, and probe by path and SHA-256;
records command, process exit, declared device/backend, observed tensor GPU ID,
caps/memory, ROI/source/frame/label, and ordered bus events. Any missing input,
wrong hash, malformed metadata, timeout, error, or missing EOS fails.

The current CPU gate cannot establish compatibility with
`tests/apps/action_recognition_3d/verify.py`.
The AMD run and exact artifact hashes remain the packet's final acceptance gate.

Trace validation uses a bounded read (16 MiB) from one no-follow file descriptor,
requires a fresh single-link regular file, and checks descriptor and pathname
identity/size/timestamps again after reading. Links, replacement during the read,
and non-object JSON events fail. These checks establish stability only during
observation; they do not authenticate arbitrary operator-provided traces or prove
future immutability. Device/backend arguments remain declarations pending the
real runtime gate.

Artifact SHA-256 is streamed from a stable regular file descriptor, checked against
model/clip pins, and recomputed for every binary/config/library/model/clip after
the child exits before publishing. A changed artifact fails. Pre/post hashes do
not prove which bytes a hostile child actually consumed or detect a transient
change restored between observations; runtime provenance still needs the owner
integration and actual acceptance gate.
