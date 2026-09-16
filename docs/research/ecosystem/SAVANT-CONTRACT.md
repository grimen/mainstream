# Savant Bring-Up Contract (Phase 4)

**Source:** static analysis of `refs/Savant` (insight-platform/Savant @ HEAD, images track DS 7.1). The exhaustive list of everything Savant touches that our runtime must provide.

## 1. Elements instantiated (factory/evidence)

| Element | Where / evidence | Our provider |
|---|---|---|
| `nvstreammux` (+demux) | pipeline.py (internal, muxer for batch) | B3 |
| `nvinfer` (primary + secondary) | `NvInserProcessor` (pipeline.py:292) w/ preproc buffer probes | A4/B4 + forked plugin |
| `nvtracker` | element_factory.py:31–64 + src-pad probe | forked plugin + A2 tracker |
| `nvvideoconvert` | sink path (source_output.py) | B2 |
| `nvv4l2h26xenc` | sink path (**combined h26x element** — must register this exact name) | B-wave encode contract (nvv4l2-properties.md) |
| `nvjpegdec` | rank-bumped in decodebin (pipeline.py:204–210) — **element must exist for rank-find to succeed** | VA-decode path (nvjpegdec contract) |
| decodebin-selected decoders | via GStreamer rank — our `nvv4l2decoder` contract must outrank where NVIDIA's would | decode element |

## 2. Properties observed (set from Savant code)

`width/height` (muxer, ×7 each), `batch-size`, `batched-push-timeout`, `process-mode` (secondary inference, ×2), `operate-on-gie-id`, `operate-on-class-ids`, `model-engine-file`, `interval`, `gpu-id`, `nvbuf-memory-type`, `compute-hw` (nvvideoconvert), `ll-lib-file`, `ll-config-file` (nvtracker).

## 3. pyds surface Savant actually calls (13× batch-meta + …)

`gst_buffer_get_nvds_batch_meta` (13), `nvds_add/acquire_obj_meta(_from_pool)`, `nvds_remove_obj_meta_from_frame`, `nvds_add_user_meta_to_obj`, `nvds_acquire_user_meta_from_pool`, `nvds_get_user_meta_type`, `get_string`, `get_ptr`, `alloc_custom_struct`, `get_nvds_buf_surface(_gpu)`, `unmap_nvds_buf_surface`.
→ **Subset of pyds-lite contract** (`contracts/pyds_lite.pyi`) except `alloc_custom_struct`/`get_ptr` — added to the pyds-lite list (A7 note: two additions, both trivial).

## 4. Version gap (DS 7.1 → 9.1 baseline)

Register both 7.1-era and 9.1-era element names (`nvv4l2h264enc`+`nvv4l2h265enc`+`nvv4l2h26xenc`); Savant's muxer property set is classic-era → B3's v1 behavioral subset covers it.

## 5. Bring-up sequence (Phase-4 runbook skeleton)

**Adapters addendum (audited 2026-09-17):** Savant adapters live in-repo (`adapters/ds/`, `adapters/gst/`) — no separate repo. Their DS surface (beyond core): `nvv4l2h264enc` + `nvv4l2h265enc` (Always-On-RTSP `encoder_builder.py`, with runtime `ElementFactory.find('nvv4l2h264enc')` codec probe in `utils.py`) and the same `nvjpegdec` rank-find as core. **All covered by B5 (three encoder names registered) + decode contract — no additional gap.**

1. Savant metadata-only pipeline (no OSD/encode) — exercises muxer/nvinfer/pyds-lite.
2. + tracker (A2) — statistical goldens only.
3. + always-on-rtsp sink (nvvideoconvert + SW encode fallback if Instinct vainfo failed).
4. Full sample (peoplenet-detector equivalent w/ OMZ model) — publish as flagship demo.

Each step gated by the previous passing goldens; blockers logged against this contract's tables (missing row = packet gap, not Savant bug).
