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

The end-to-end test hash-checks a publicly released, BSD-3-Clause
[SONYC-trained System-2 checkpoint](https://huggingface.co/JinchengPeng520QMUL/msc-urban-sound-tagging-models),
then exports it to ONNX. The model's input is FP32 `[1,1,635,128]`; its 37
outputs are the publisher's sorted coarse and fine presence columns from the
public [SONYC-UST taxonomy](https://zenodo.org/records/3966543). Its published
per-mel normalization is embedded in the ONNX graph. The sample config is
copied to a temporary directory and only its ONNX path, label path, and class
count are replaced. Both unchanged sample programs ran to EOS on the RX 7900 XT
and printed `5_alert-signal` for the generated two-tone WAV. The separate
`generate_sonyc_probe.py` creates an untrained 31-output backend probe and is
**not** used as classification acceptance evidence.
`rocprofv3` recorded 214 kernel dispatches on the RX 7900 XT (`gfx1100`),
including convolution, reduce-max, and classifier dot/sigmoid kernels, for
the trained-model Flow run.

The export requires Python packages `torch`, `torchvision`, `onnx`, and `numpy`.
Set `SONYC_MODEL_PYTHON` to that Python executable when it differs from the
sample's PyServiceMaker Python. `SONYC_PUBLIC_CACHE` can point to a directory
that already holds the three verified public model artifacts. Checkpoint
SHA-256: `639ad618d6cb5908ae65c1971e97914161a7532b1770461437542ba474e1ed1d`.
The architecture adaptation retains its publisher's BSD-3-Clause notice in
`tests/libs/gstelements/nvinferaudio/SONYC-PUBLIC-LICENSE.txt`.

Limits: only S16LE and F32LE host audio are transformed; sample rate must match
`audio-transform`. A single best-scoring label is attached per frame. The model
input is FP32 `[1,1,frames,num_mels]`, with common input names tried in order.
The public model was trained on librosa log-mel features; this implementation's
host transform follows the documented DeepStream settings but is not proven
numerically identical to librosa. ORT and MIGraphX execution are conditional on
their runtimes. The sample's original 31-class NVIDIA model and label files at
`/opt/nvidia/deepstream/deepstream/samples/models/SONYC_Audio_Classifier/`
are not in this repository, so exact model-output parity is unverified. The
end-to-end test passes the exported model's config through the samples' existing
`--infer-config` option. A mux chunk with multiple complete windows is drained
at the configured audio hop size.
