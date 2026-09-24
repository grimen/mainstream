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
Pipeline API samples now construct audio graphs and reach this element with a
generated WAV; both fail at startup because their configured SONYC ONNX file is
absent.

Limits: only S16LE and F32LE host audio are transformed; sample rate must match
`audio-transform`. A single best-scoring label is attached per frame. The model
input is assumed to be FP32 `[1,1,num_mels,frames]`, with common input names
tried in order. The exact SONYC mel normalization and ONNX input/output shape
cannot be verified without the SONYC model. ORT and MIGraphX execution are
conditional on their runtimes and were not available in the Ubuntu validation
image. The sample's model and label files at
`/opt/nvidia/deepstream/deepstream/samples/models/SONYC_Audio_Classifier/`
are not in this repository. A long audio chunk currently emits one inference
window when it first becomes ready; subsequent calls advance the window.
