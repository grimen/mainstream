# nvinferaudio (#430)

This is a clean-room host audio classifier built from the open `nvbufaudio.h` and
`nvds_audio_meta.h` contracts, the Apache-2.0 PyServiceMaker samples, and public
GStreamer documentation. No closed inference binary was used.

The `nvinferaudio` factory accepts the sample's `config-file-path`, `unique-id`,
boxed `audio-transform`, `audio-framesize`, `audio-hopsize`, and `batch-size` properties. It
reads `NvBufAudio` batches from `nvstreammux`, accumulates per-source audio
windows, computes a host log-mel spectrogram with a mixed-radix FFT and a
triangular mel bank, runs an ONNX model through the existing optional CPU ONNX
Runtime wrapper or MIGraphX provider, and attaches `NvDsClassifierMeta` and
`NvDsLabelInfo` to `NvDsAudioFrameMeta`. It forwards the original audio batch.
The SONYC `[class-attrs-all] threshold` is honored. The unchanged Flow and
Pipeline API samples reach EOS with a generated 11-second WAV and print labels
from classifier metadata. The reproducible test command is:

```sh
python3 tests/libs/gstelements/nvinferaudio/run_sonyc_e2e.py build
```

The test generates a SONYC-interface ONNX probe and 31 labels from the public
[SONYC-UST taxonomy](https://zenodo.org/records/3966543). The probe scores
depend on mel-band values and are computed by the real inference backend;
it is **not a trained SONYC classifier**. Its input/output contract is FP32
`[1,1,635,128]` → 31, matching the public DeepStream sample model shape.
On the RX 7900 XT, `rocprofv3` recorded `reduce_max_kernel`, `gather_kernel`,
and `mul_add_sigmoid_kernel` dispatches for this probe. Both sample programs
ran to EOS and printed `5_alert-signal` with the generated WAV.

Limits: only S16LE and F32LE host audio are transformed; sample rate must match
`audio-transform`. A single best-scoring label is attached per frame. The model
input is FP32 `[1,1,frames,num_mels]`, with common input names tried in order.
The exact SONYC mel normalization and trained-model output cannot be verified
without the original model. ORT and MIGraphX execution are conditional on their
runtimes. The sample's original model and label files at
`/opt/nvidia/deepstream/deepstream/samples/models/SONYC_Audio_Classifier/`
are not in this repository. The end-to-end test passes a generated inference
config through the samples' existing `--infer-config` option. A mux chunk with
multiple complete windows is drained at the configured audio hop size.
