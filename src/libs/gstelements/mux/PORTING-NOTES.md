# Packet B3 — nvstreammux / nvstreamdemux porting notes

Fork originals (`src/gst-plugins/gst-nvmultistream2/**`, `src/utils/nvstreammux/**`)
are read-only. This tree is a contract-faithful v1 reimplementation, not a
CUDA line-by-line port.

## Reimplemented (v1)

- Element names `nvstreammux` / `nvstreamdemux`.
- Property **names and defaults** copied from
  `gstnvstreammux.cpp` `g_object_class_install_property` / `g_param_spec_*`:
  `batch-size` (0), `batched-push-timeout` (33000 µs), `num-surfaces-per-frame` (1),
  `config-file-path` (NULL), `attach-sys-ts` (TRUE), `max-latency` (0),
  `sync-inputs` (FALSE), `frame-num-reset-on-eos` (FALSE),
  `frame-num-reset-on-stream-reset` (FALSE), `frame-duration` (CLOCK_TIME_NONE),
  `drop-pipeline-eos` (FALSE).
- Classic-era `width` / `height` (defaults 1280 / 720 from the same file's
  `DEFAULT_WIDTH` / `DEFAULT_HEIGHT` fields). Not installed as GObject
  properties on nvmultistream2; Savant and `deepstream_streammux.c` still set
  them. Installed here so CPU pipelines can scale at the mux surface.
- Request sink pads `sink_%u`, always-present `src`. Demux: always `sink`,
  request `src_%u`.
- Audio request pads `sink_audio_%u` (documented name; NVIDIA uses the same
  `sink_%u` template for audio XOR video). Caps: `audio/x-raw` S16LE/F32LE
  interleaved. Always-pad `src_audio` emits an `NvBufAudio` wrap (fork
  `gstnvstreammux_audio.cpp`) so video `src` is not replaced. Same
  batch-size / batched-push-timeout policy as video, independent queues.
- Batching policy (v1 subset of the fork push loop): emit when `batch-size`
  buffers have arrived **or** `batched-push-timeout` microseconds after the
  first buffer of the current batch. `batch-size=0` does not form batches.
- Output `video/x-raw` (and `video/x-raw(memory:NVMM)`) NV12 / RGBA / I420.
  Batch surface is `NVBUF_MEM_CUDA_DEVICE` (SYSTEM fallback). When HIP is
  present, compose is D2D into the dest slot (`mux_hip.cu`); host-mapped
  inputs H2D. Dest is not `NvBufSurfaceMap`'d for a host memcpy. Host
  `gst_nv_mux_blit_frame` remains the fallback. Device-backed batches wrap
  qdata `"nvbufsurface"` without D2H; host-input batches still copy slot 0
  for GstVideoFilter. The worker loop starts at READY→PAUSED so preroll can
  drain before EOS.
- `NvDsBatchMeta` via libnvds_meta + libnvdsgst_meta: `frame-num` (per-pad
  counter from 0), `source-id` / `pad_index` from `sink_%u`.
- `nvstreamdemux` splits a batch by `pad_index` onto `src_%u`, copying one
  surface + frame meta per output.

## Config file

- `config-file-path` is parsed via the forked `MuxConfigParser` (YAML `.yml`/
  `.yaml` or INI) behind `mux_config.cpp`. Applied keys: `batch-size` (fills
  or overrides the GObject), plus stored `max-same-source-frames`,
  `adaptive-batching`, `algorithm-type`, per-source `source-config-*`.

## Deferred

- Round-robin scheduling using `max-same-source-frames` / `adaptive-batching`
  / `algorithm-type` (values are parsed; FIFO batching is still v1).
- Audio demux (`nvstreamdemux` audio/x-raw split) and `NvDsAudioFrameMeta`
  (`nvds_create_audio_batch_meta` lives in nvds_meta, not this packet).
- `sync-inputs` NTP / peer-latency pacing (`gstnvtimesynch`, `gstnvstreammux_ntp`).
- `live-source` GObject property (classic-era; not in nvmultistream2 specs).
- `num-surfaces-per-frame` > 1 field-weaved compose.
- `dropped` signal.
- Shared-memory wrap of batched NVMM surfaces (demux currently copies).
- Goldens / T4 statistical multi-source soak (A6).
