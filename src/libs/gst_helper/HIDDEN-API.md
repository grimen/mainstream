# Hidden helper symbols (packet A10)

Frozen in `abi/gst_helper.sym` (#32). New symbols need an A8 abi-bump.

| Symbol | Signature | Semantics | Evidence |
|---|---|---|---|
| `gst_nvds_buffer_pool_new` | `GstBufferPool *(void)` | NvDs GstBufferPool; alloc wraps `NvBufSurface`. Fixed raw caps select the surface color format; unsupported formats are rejected. A failed requested memory-type allocation fails activation/acquisition rather than silently returning SYSTEM memory. GStreamer retains the configured minimum, maximum, reuse, and reset behavior. | `includes/gstnvdsbufferpool.h`; `gstnvvideotestsrc.cpp`; `gstnvimagedec.cpp`; `gstnvdewarper.cpp` |
| `gst_nvds_buffer_pool_get_type` | `GType(void)` | GObject type | header |
| `configure_source_for_ntp_sync` | `void(GstElement *)` | `ntp-sync` on rtspsrc; `source-setup` on uridecodebin | `includes/nvdsgstutils.h`; `deepstream_source_bin.c` |
| `nvds_get_current_utc_time` | `gint64(void)` | UTC milliseconds (`g_get_real_time()/1000`) | already in `gst_helper.sym`; in-tree `deepstream_c2d_msg_util.c` has a *static* `time_t` namesake — different type, not this export |
| `nvds_bin_bus_handler` | `guint(GstElement *, GMainLoop *)` | bus watch; EOS/ERROR quits loop | already in `gst_helper.sym`; in-tree `gst-nvdssr.c` has a *static* `GstBusSyncReply` namesake — different type |

## Latency meta family (#316)

Declared in open headers (`includes/nvds_latency_meta.h`, `includes/nvds_latency_meta_internal.h`), so these are not hidden symbols. The headers leave some behaviour open. The table records what the Apache call sites pin down. Each consumer Makefile links `-lnvds_meta -lnvdsgst_meta -lnvdsgst_helper`, so any of the three satisfies the linker. PARITY places the family here. Added to `abi/gst_helper.sym` as an additive abi-bump (TEST-ABI-SPEC §2.1).

| Symbol | Semantics chosen | Evidence |
|---|---|---|
| `nvds_get_enable_latency_measurement` / `nvds_get_latency_measurement_silent` / `nvds_get_enable_per_component_latency_measurement` | `TRUE` iff `NVDS_ENABLE_LATENCY_MEASUREMENT` / `NVDS_LATENCY_MEASUREMENT_SILENT` / `NVDS_ENABLE_COMPONENT_LATENCY_MEASUREMENT` is exported. Read once, at the first call, and cached for the process, so a disabled switch costs one cached check per buffer and nothing more. Set the variables before the first latency call; changes after that are not seen. | header doc ("is exported"); performance |
| `nvds_get_current_system_timestamp` | wall-clock **milliseconds** as `gdouble` | `NvDsFrameLatencyInfo.latency` is ms (header) and is a difference of these stamps (`gstnvstreammux_impl.h:67`, `gstnvstreammux_pads.cpp:289`) |
| `nvds_set_latency_metadata_ptr` / `nvds_copy_latency_meta` / `nvds_release_latency_meta` | heap `NvDsMetaCompLatency`. Copy and release take the `NvDsUserMeta *`, copy returns a new payload, release frees `user_meta_data`. | `gstnvstreammux_pads.cpp:267-270`; `gstnvstreamdemux.cpp` `copy_user_meta` (`copy_func(src_user_meta, NULL)`) |
| `nvds_set_input_system_timestamp` | Attaches `NVDS_LATENCY_MEASUREMENT_META` user meta to `batch_user_meta_list` and stamps `component_name` (truncated to 63) and `in_system_timestamp`. Non-NULL whenever any of the three switches is on. Returns NULL with no batch meta or when every switch is off (plugins call it unconditionally). | mux calls it under `enable \|\| silent` (`gstnvstreammux_pads.cpp:85-87`) and dereferences the result unchecked (`:253-255`); dsexample, nvtracker, etc. call it unconditionally |
| `nvds_set_output_system_timestamp` | stamps `out_system_timestamp` on the latest entry of that component that has no output time yet. `FALSE` if there is no such entry or no batch meta. | header |
| `nvds_measure_buffer_latency` | One entry per frame (`NVDS_FRAME_META` / `NVDS_AUDIO_FRAME_META`) that has matching `(source_id, frame_num)` latency metas. `comp_in_timestamp` is the earliest `in_system_timestamp` among them (the decoder stamp when present). `latency` is now minus that value, in ms. At most `max_frames_in_batch` entries. Prints `Comp name = …` lines when component measurement is on and silent is off. | header; `deepstream_app.c` `latency_measurement_buf_prob`; demux keeps per-stream metas by `(source_id, frame_num)` |
| `nvds_add_reference_timestamp_meta` | Does nothing when every switch is off, like `set_input`. Otherwise attaches a `GstReferenceTimestampMeta` with reference caps `timestamp/x-nvds-latency, component_name=(string), frame_num=(int), in_timestamp=(double), out_timestamp=(double)`. If the buffer already carries a stamp for the same component, the call keeps `in_timestamp` and updates `out_timestamp` and `frame_num`. This covers input metas copied to the output by `GstVideoDecoder`. | field names and types: `gstnvstreammux_pads.cpp:220-243`. Caps name is ours; the consumer matches the meta API only |

## Stream EOS messages (#640)

Declared in `includes/gst-nvmessage.h`. Additive abi-bump on `abi/gst_helper.sym`. The element-message structure name is `nv-stream-eos` and the field is `stream-id`, matching the `nv-pad-*` / `source-id` shape in `nvevent.c`. Callers use only the three functions.

| Symbol | Semantics |
|---|---|
| `gst_nvmessage_new_stream_eos` | Element message carrying one stream id |
| `gst_nvmessage_is_stream_eos` | True only for a message from `new_stream_eos` |
| `gst_nvmessage_parse_stream_eos` | Writes the stream id. False for a null message, a null out-pointer, pipeline EOS, or any other element message |

## Not in this library

Latency shared-memory family (`nvds_init/get/update/cleanup_shared_*`, FPS pair) is Apache-2.0 in `src/utils/nvds_rest_server/nvds_rest_metrics.*` and must not be duplicated here (PR-31).
