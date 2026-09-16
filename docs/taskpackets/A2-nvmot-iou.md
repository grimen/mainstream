# Packet A2 — NvMOT IOU Tracker

**Model:** Kimi · **Wave:** 1 (day 1) · **Blocked by:** —

## Objective
Implement an IOU-based multi-object tracker as a loadable NvMOT library (`libnvds_nvmot_iou.so`) — the open replacement for NVIDIA's closed `libnvds_nvmultiobjecttracker.so` IOU mode.

## Inputs (read-only)
- `includes/nvdstracker.h` (frozen ABI: 9 entry points, 19 structs)
- Copy in `docs/research/contracts/nvdstracker.h`
- Public DS docs semantics for IOU tracker config (NVIDIA plugin guide, Gst-nvtracker → "IOU Tracker"): matching thresholds, per-class handling, `NvMOT_Config` custom-file parsing
- Fork `gst-nvtracker` source (how the plugin calls the ABI — read-only)

## Ownership
- `src/libs/tracker/iou/**`, `tests/libs/tracker/iou/**`

## Contract
Implement all entry points: `NvMOT_Init`, `NvMOT_DeInit`, `NvMOT_Process`, `NvMOT_Query`, `NvMOT_RemoveStreams`, `NvMOT_UpdateParams`, `NvMOT_RetrieveMiscData` (may be a no-op returning not-supported where the ABI allows). C++ linkage per header (note `NvMOT_UpdateParams` takes `std::string`).

## Method
1. Tests first with synthetic frame sequences (fixed-seed motion): known track IDs, expected births/deaths after `maxInactiveFrames`, per-class thresholds.
2. Greedy/Hungarian IOU association (either; document choice), per-class config from `NvMOTConfig` customConfigFilePath parsing.
3. Emit `NvMOTTrackedObjBatch` exactly as the ABI's `placeholder` conventions require (read the plugin's consumption in `gst-nvtracker`).

## Verification gate (CI)
Unit tests green; ABI test: `dlopen` + call every entry point; symbol test (`nm -D`) shows exactly the 9 required exports; no CUDA/GStreamer deps (pure C++ + stdlib).

## Done means
On hardware week, `nvtracker ll-lib-file=<this .so>` works in a pipeline; config compatible with sample `config_tracker_IOU.yml` values.

## Forbidden
Touching `gst-nvtracker` plugin source; adding non-ABI exported symbols; linking anything beyond libstdc++.
