# Hidden helper symbols (packet A10)

Frozen in `abi/gst_helper.sym` (#32). New symbols need an A8 abi-bump.

| Symbol | Signature | Semantics | Evidence |
|---|---|---|---|
| `gst_nvds_buffer_pool_new` | `GstBufferPool *(void)` | NvDs GstBufferPool; alloc wraps `NvBufSurface` | `includes/gstnvdsbufferpool.h`; `gstnvvideotestsrc.cpp` |
| `gst_nvds_buffer_pool_get_type` | `GType(void)` | GObject type | header |
| `configure_source_for_ntp_sync` | `void(GstElement *)` | `ntp-sync` on rtspsrc; `source-setup` on uridecodebin | `includes/nvdsgstutils.h`; `deepstream_source_bin.c` |
| `nvds_get_current_utc_time` | `gint64(void)` | UTC milliseconds (`g_get_real_time()/1000`) | already in `gst_helper.sym`; in-tree `deepstream_c2d_msg_util.c` has a *static* `time_t` namesake — different type, not this export |
| `nvds_bin_bus_handler` | `guint(GstElement *, GMainLoop *)` | bus watch; EOS/ERROR quits loop | already in `gst_helper.sym`; in-tree `gst-nvdssr.c` has a *static* `GstBusSyncReply` namesake — different type |

## Not in this library

Latency shared-memory family (`nvds_init/get/update/cleanup_shared_*`, FPS pair) is Apache-2.0 in `src/utils/nvds_rest_server/nvds_rest_metrics.*` and must not be duplicated here (PR-31).
