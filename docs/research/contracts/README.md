# Contract Extraction Results (no-GPU research)

**Date:** 2026-09-16 · Inputs: DeepStream fork @ v9.1.0, NVIDIA DS 9.1 plugin guide

## A1 — Clean-room API inventory (Tier-1 targets)

Extracted to `api-*.txt` files in this directory (functions + structs per header):

| Header | Functions | Structs | Feeds clean-room item |
|---|---|---|---|
| `nvdsmeta.h` | **63** | 12 (NvDsBatchMeta, NvDsFrameMeta, NvDsObjectMeta, …) | libnvds_meta (CLEANROOM #1) |
| `gstnvdsmeta.h` | 6 | 1 | libnvdsgst_meta (#2) |
| `nvdsgstutils.h` | **1** (`configure_source_for_ntp_sync`) | 0 | see "hidden API" below |
| `gstnvdsbufferpool.h` | 2 (`gst_nvds_buffer_pool_new`, `_get_type`) | — | libnvdsbufferpool (#6) |
| `nvds_utils.h` | 1 | — | libnvds_utils (#4) |
| `nvds_logger.h` | 3 | — | libnvds_logger (#5) |
| `nvbufsurface.h` | 22 | 26 | NvBufSurface-over-VA (#7) |
| `nvbufsurftransform.h` | 14 | 13 | transform family (#8) |
| `nvdstracker.h` | 9 entry pts | 19 | NvMOT trackers (#4-design) |

**Hidden cross-component API (76 symbols)** called in Apache sources but declared in **no public header** — signatures must be derived from call sites (permitted input). The load-bearing ones for v1: `nvds_bin_bus_handler`, `nvds_get_current_utc_time`, `nvds_init_shared_frame_latency_data` + latency-metrics family (rest-server header only), `nvds_mask_utils_resize_to_binary`. Most of the 76 are component-internal (kafka/msg2p) — only cross-linker ones matter. **Action:** during Tier-1 implementation, generate the definitive per-lib symbol list by linking forked plugins against our clean-room libs and letting the linker enumerate undefined symbols — the linker is the oracle.

## A2 — nvinfer config grammar

`nvinfer-config-keys.txt` (this directory): **114 unique keys** merged from the YAML parser (`gstnvinfer_yaml_parser.cpp`, 95) and the INI parser (`gstnvinfer.cpp`, 31). Covers `[property]`, `[class-attrs-*]` groups. Use as exhaustive compat-test fixtures; parser code itself is forked/reused, so risk is low.

## A3 — NvMOT ABI (tracker contract)

`nvdstracker.h` copied here. Mandatory entry points: `NvMOT_Init`, `NvMOT_DeInit`, `NvMOT_Process`, `NvMOT_Query`, `NvMOT_RemoveStreams`, `NvMOT_UpdateParams`, `NvMOT_RetrieveMiscData`. 19 structs incl. `NvMOTConfig`, `NvMOTFrame`, `NvMOTObjToTrack(List)`, `NvMOTTrackedObj(List/Batch)`, `NvMOTRect`. Open-tracker design: IOU first (simplest association, validates the full ABI), then SORT (Kalman), ByteTrack (score-aware association). All CPU-only — **implementable pre-hardware**.

## A4 — Element contracts for closed elements

- `nvvideoconvert`: full property table + caps format matrix captured → `interop/DESIGN.md` §5.
- `nvv4l2decoder`/`nvv4l2h264enc/h265enc/h26xenc`: extract property tables at implementation time from `https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_plugin_gst-nvvideo4linux2.html` (page confirmed live; decoder+encoder sections).
- `nvstreammux` (classic + new): **source available** — no contract extraction needed, behavior comes from forked `gst-nvmultistream2` + `src/utils/nvstreammux`.

## A5 — Golden-metadata conformance design

- Format: **msgconv minimal/JSON payload** (open source, stable schema `nvdsmeta_schema.h`).
- Method: run identical pipeline (sample videos, fixed seeds/trackers disabled first) on NVIDIA reference (CI T4) → capture msgconv output per frame → same on AMD → field-normalized diff (floats tolerant, ints exact).
- Phasing: start with detector-only pipelines (deterministic), add tracker later (non-deterministic → compare statistics not sequences).
- Harness lives in CI from Phase 2; golden corpus stored as LFS artifacts per sample-app.

## A6 — pyds surface (pyds-lite cut)

Bindings = 13 modules (`bind*.cpp`, deepstream_python_apps — cloned to `refs/`). Hot API by usage count across sample apps (top): `gst_buffer_get_nvds_batch_meta` (34), `get_string` (15), display-meta acquire/add (5+5), user-meta (2-4), **buf surface map/unmap + `get_nvds_buf_surface(_gpu)`** (2+2+2 — the GPU-frame path), meta locks (2+2), segmentation masks (2). 

**pyds-lite v1 =** batch/frame/object/classifier/display/user meta access + `get_nvds_buf_surface(_gpu)`/`unmap` returning CuPy/NumPy views over HIP memory + meta locks. That covers deepstream-test1/2/3 and Savant's usage (see ecosystem/NOTES.md).
