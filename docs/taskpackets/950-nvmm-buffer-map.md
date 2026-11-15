# Packet 950 — NVMM buffer mapping exposes NvBufSurface

Issue: https://github.com/grimen/mainstream/issues/950
Parent: #55

## Contract

CUDA-device NVMM video buffers delivered by the mux must map to their actual `NvBufSurface`, matching the unmodified NVIDIA application pattern `gst_buffer_map` → cast `GstMapInfo.data` → `gst_buffer_unmap` → use the surface. The pointer remains owned by the buffer after unmap. System-memory video buffers retain raw-pixel mapping and existing video-frame interoperability. Do not copy the public surface structure or edit frozen headers.

## Ownership

- `docs/taskpackets/950-nvmm-buffer-map.md`
- `src/libs/gstelements/mux/mux_blit.c`
- `src/libs/gstelements/mux/mux_blit.h`
- `src/libs/gstelements/mux/gstnvstreammux.c`
- `src/libs/gstelements/tiler/gstnvmultistreamtiler.c`
- `tests/libs/gstelements/mux/test_nvstreammux.c`
- `tests/libs/gstelements/mux/test_nvstreammux_gpu.c`
- `tests/libs/gstelements/tiler/test_nvmultistreamtiler.c`
- `docs/parity/CHANGELOG.md` (one entry)

Do not edit NVIDIA application sources, the object-encoder implementation, or unrelated plugins.

## Verification

- The new GPU regression fails before implementation and validates the actual surface pointer after `gst_buffer_unmap`.
- Existing mux CPU/GPU, demux, convert, decoder, metadata, and object-encoder tests pass on the RX 7900 XT.
- Combined with #949's production-only test4 harness, unchanged test4 reaches EOS with VA decoding and JSON/bbox evidence.
- Native gates, formatter/linter, linker oracle, and boundary guard pass.

## Done

The issue's Done criteria pass locally, the branch contains only owned changes, and the PR contains `Closes #950` and `Refs #55`.
