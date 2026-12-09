# RX 7900 XT standalone graph-replay experiment, 2026-12-02

YOLO11n B1 FP16 compiled GPU/offload-copy-zero program, stable input/output addresses, synchronous completion after every call. This standalone public MIGraphX/HIP API experiment compares ordinary execution with captured replay. It is not the public provider wrapper or a pipeline acceptance result.

The captured graph has 120 nodes. Before timing, all 705,600 float output values match ordinary execution for both all-zero and 0.25 input tensors, with distinct references. Outputs are cleared before replay to verify writes. No FPS assertion is used.

| Mode | Median backend calls/s | Three observations |
|---|---:|---|
| Ordinary | 465.606 | 464.697, 465.606, 467.165 |
| Graph replay | 1053.415 | 1055.399, 1053.415, 1052.785 |

Median speedup is 2.262× in this short experiment. Each observation has 500 synchronous calls after warm-up, with GPU clocks unpinned. This supports tests for an opt-in provider implementation in #993. Changing addresses, unsupported capture, errors/retry, borrowed output lifetime, cancellation and graph resource bounds still require production contract gates. No provider or pipeline parity claim is made.

Raw log, model/compiled-engine/source/binary hashes, compiler/command manifest and complete standalone source are in `raw-evidence.tar.gz`.
