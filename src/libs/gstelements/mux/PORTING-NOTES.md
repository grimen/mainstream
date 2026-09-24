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
- Audio, DS 9.1 shape (#336, fork `gstnvstreammux.cpp` +
  `gstnvstreammux_audio.cpp`): the `sink_%u` template also takes
  `audio/x-raw` S16LE/F32LE interleaved (raw or `memory:NVMM`), and `src` also
  carries `audio/x-raw(memory:NVMM)`. The first audio caps on a `sink_%u` flip
  the mux to audio. `sink_%u` pads carry audio or video, never both: caps of
  the other kind are refused with an element warning. Each `src` buffer wraps
  an `NvBufAudio` (`batchSize` = batch-size, `numFilled` = entries) and
  carries an `NvDsBatchMeta` (`NVDS_BATCH_GST_META`, `max_frames_in_batch` =
  batch-size) holding one `NvDsAudioFrameMeta` per entry. That meta has
  pad/source ids, batch_id, a per-pad `frame_num`, buf_pts, ntp, and
  `num_samples_per_frame` = bytes / (channels × bpf) as in the fork macro.
  It also carries rate/channels/format/layout, and the input GstMeta as
  frame user meta. The same batch-size / batched-push-timeout / config-file
  batch selection as video applies.
- NVMM audio input (a batch from another nvstreammux) is re-batched. Its
  `audioBuffers[]` entries are appended with the PCM deep-copied, and they
  count against batch-size. A buffer that does not fit waits for the next
  batch, as `copy_buf` does. Its frame metas are copied with `batch_id`
  rewritten, or synthesized from the entries when it has no batch meta.
- The audio batch meta is built in `mux_audio_meta.c` from public
  `nvdsmeta.h` calls. `libnvds_meta` does not export the `nvds_audio_meta.h`
  API yet. Switch to `nvds_create_audio_batch_meta` & co. once it does.
- Extension: request pads `sink_audio_%u` batch audio independently onto the
  always-pad `src_audio`, with the same NvBufAudio + meta, so a single
  element can carry video on `src` and audio on `src_audio`.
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
  surface + frame meta per output. See "nvstreamdemux (#337)" below.

## Config file

- `config-file-path` is parsed via the forked `MuxConfigParser` (YAML `.yml`/
  `.yaml` or INI) behind `mux_config.cpp`. The wrapper exposes every key
  (`[property]` incl. `max-fps-control`, any `[source-config-N]`); common keys
  missing from the file carry the `MuxConfigParser.h` defaults (#334).
- `batch-size` in the file overrides the property regardless of set order: the
  file is re-applied at READY→PAUSED like `configure_module`. Without the key
  the property wins.
- With a config file, each video batch is selected like
  `BatchPolicy::form_batch`: at most `min(max-same-source-frames,
  max(batch-size, max-num-frames-per-batch))` frames per source (Apache code;
  the public docs say `min(max-same-source-frames, max-num-frames-per-batch)`);
  sources in ascending `priority` value, round-robin within a priority for
  `algorithm-type=1`. Partial batches still flush on `batched-push-timeout`.
- Without a config file, v1 FIFO batching is unchanged.

## Deferred

- `adaptive-batching` (batch = sources × surfaces; parsed, not applied — #281).
- `overall-min-fps` / `overall-max-fps` / `max-fps-control` pacing and
  `enable-source-rate-control` + per-source `max-fps`/`min-fps` (parsed, not
  applied; partial-batch deadline is still `batched-push-timeout`).
- DS applies parser defaults (`max-same-source-frames=1`) even without a config
  file; here file-less batching stays FIFO.
- `NvDsAudioFrameMeta` on demux audio outputs. The mux attaches a mux-private
  audio batch meta (#336), but `nvds_create_audio_batch_meta` lives in
  nvds_meta, not this packet. The audio split itself is done (#337).
- Zero-copy audio batching: the fork points `dataPtr` into the input buffer
  and keeps that buffer alive. Here the PCM is copied into the batch.
- Component latency meta on audio batches (`add_component_latency_metadata`).
- Audio in config-file batching counts buffers, not NVMM entries.
- `sync-inputs` NTP / peer-latency pacing (`gstnvtimesynch`, `gstnvstreammux_ntp`).
- `live-source` GObject property (classic-era; not in nvmultistream2 specs).
- `num-surfaces-per-frame` > 1 field-weaved compose.
- `dropped` signal.
- Shared-memory wrap of batched NVMM surfaces (demux currently copies; see
  #337 notes).
- Goldens / T4 statistical multi-source soak (A6).

## nvstreamdemux (#337)

The contract is the Apache `gst-nvmultistream2/gstnvstreamdemux.cpp`. Tests are in
`tests/libs/gstelements/mux/test_nvstreamdemux.c`.

Matches the fork:

- Metadata "Stream demultiplexer 2" / "Generic" / "1-to-N pipes stream
  demultiplexing". The sink takes video (NVMM, and system memory for our CPU
  mux) and `audio/x-raw(memory:NVMM)` S16LE/F32LE interleaved. `src_%u` offers
  video and `audio/x-raw`.
- Audio: each `NvBufAudio` entry goes to `src_<sourceId>` as a zero-copy wrap
  of `dataPtr`, which holds a ref on the batch buffer. PTS is `bufPts` and
  DURATION is `duration`. Src caps are the sink caps without `memory:NVMM`.
  Every entry is split before any push, and pushing stops only on
  `GST_FLOW_ERROR`.
- Each src pad gets one STREAM_START before its caps: `unique-stream-id-<idx>`,
  or `stream-id-str` from update-caps. The upstream STREAM_START and TAG events
  are dropped.
- Sink CAPS goes to every pad and replaces per-stream update-caps.
  `num-surfaces-per-frame` (a caps field) groups N consecutive surfaces and
  their frame metas (`batch_id` 0..N-1) into one output.
- `GST_NVEVENT_UPDATE_CAPS` fields are `stream-id`, `width-val`, `height-val`
  and `stream-id-str`. The fork reads them as uint; int is also accepted,
  because the videotemplate call site builds int. The event sets that pad's
  width/height and sets `batch-size=1` when the field exists.
  `GST_NVEVENT_PAD_ADDED` / `PAD_DELETED` are consumed.
- Output PTS is `frame_meta->buf_pts`. Every stream in a batch is pushed, and
  the chain returns the last push's flow (NOT_LINKED counts as OK).
- `NVDS_BUFFER_GST_AS_FRAME_USER_META`: the payload buffer's GstMetas are
  copied onto the output and the user meta is removed. A carried GstVideoMeta
  is skipped because the host wrap already has one.
- Batch `NVDS_LATENCY_MEASUREMENT_META` whose `(source_id, frame_num)` matches
  the stream is copied via `copy_func(user_meta, NULL)`.
- Releasing a pad before EOS logs the fork's error. Nothing else happens.

Mainstream choices (our nvstreammux emits no per-stream nvevents):

- A plain SEGMENT and a plain EOS go to every src pad. The fork ignores both
  and waits for `GST_NVEVENT_STREAM_SEGMENT` / `STREAM_EOS`.
- A pad that has no caps yet gets stream-start, caps and segment right before
  its first buffer or EOS. This covers pads requested mid-stream, as in
  `deepstream-demuxer-dynamic`; the fork would skip such a pad until
  update-caps arrived. A released and re-requested pad gets a fresh
  stream-start. The fork keeps the old "sent" flag.
- Update-caps received before the pad exists are kept for that index.
- Audio batches do not need `NvDsBatchMeta`; the fork errors without it. Our
  mux does not attach one yet.

Deferred:

- Per-stream `GST_NVEVENT_STREAM_EOS` / `STREAM_SEGMENT` / `STREAM_START` /
  `STREAM_RESET`, the stream-eos `GST_EVENT_SINK_MESSAGE`, and the
  `batch-size` / `num-surfaces-per-buffer` queries. Their parsers
  (`gst_nvevent_parse_*`, `gst_nvmessage_*`, `gst_nvquery_*`) exist only in
  the closed `libnvdsgst_helper`. They need clean-room implementations in
  `gst_helper` (A8 abi-bump) and emission from nvstreammux. Until then these
  events are forwarded unchanged.
- Zero-copy video: the fork's output is a shallow `NvBufSurface` pointing at
  `surfaceList + index`. Our surface lib keeps per-batch private state behind
  the public struct, so a view is not safe to pass to `NvBufSurface*` APIs. We
  copy each slot into its own surface instead.
- `NvDsAudioFrameMeta` on audio outputs (see above).
