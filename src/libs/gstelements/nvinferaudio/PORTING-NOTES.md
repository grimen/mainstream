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
count are replaced. The runner uses the samples' existing `--audio-transform`
option to select the checkpoint's librosa 0.11 frontend: centered STFT,
periodic Hann, Slaney mel scale and area normalization, 20 Hz minimum,
694-sample hop, and 635-frame truncation. Contract tests compare this transform
to frozen librosa output within 0.03 dB for a complete 7×3 fixture and 0.05 dB
for selected bins across the 635×128 two-tone fixture. The same WAV's
independent PyTorch/librosa reference gives `5_alert-signal` a score of
`0.8297516` (highest of 37 labels). Both unchanged sample programs ran to EOS
on the RX 7900 XT and printed that label. The separate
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
The Slaney frontend port retains the librosa ISC notice in `LIBROSA-LICENSE.txt`.
For a full feature and score oracle, install `librosa==0.11.0` in the model
Python and run:

```sh
python3 tests/libs/gstelements/nvinferaudio/verify_sonyc_frontend.py build build/model-cache
```

It compares all 81,280 log-mel values against the publisher's preprocessing.
On the generated WAV the maximum difference was `0.00000763` dB, and the
checkpoint's top class and score agreed (`5_alert-signal`, about `0.82975`).

Limits: only S16LE and F32LE host audio are transformed; sample rate must match
`audio-transform`. A single best-scoring label is attached per frame. The model
input is FP32 `[1,1,frames,num_mels]`, with common input names tried in order.
The original DeepStream transform remains the default when `frontend=librosa`
is not selected. ORT and MIGraphX execution are conditional on their runtimes.
The sample's original 31-class NVIDIA model and label files at
`/opt/nvidia/deepstream/deepstream/samples/models/SONYC_Audio_Classifier/`
are not in this repository, so exact model-output parity is unverified. The
end-to-end test passes the exported model's config through the samples' existing
`--infer-config` option. A mux chunk with multiple complete windows is drained
at the configured audio hop size.
