# Packet 349 — GPU text / glyph atlas

Issue #349. Branch `packet/349` from `integration/v0.1`. Parent epic #173. Refs #55.

## Objective

Replace the fixed 8×8 OSD stamp and the per-call full-frame HIP copy with a CPU-built glyph atlas whose slot extent follows the requested size, and HIP blending straight into a device-resident RGBA surface.

## Ownership

- `src/libs/gstelements/osd/**` (not `src/utils/nvll_osd_hip/**`)
- `tests/libs/gstelements/osd/**`
- this packet

## Out

`includes/`, `nvbufsurface_va.h`, `provider.h`, frozen headers, and A3's `src/utils/nvll_osd_hip`. Do not reopen closed OSD packets. Do not touch #279–#283.

## Contract

- Glyph cell is `osd_text_cell(font_size)`: 0 selects 8, otherwise the size clamped to `OSD_TEXT_MAX_CELL` (128). Atlas slots are that cell, not a shared 8×8 bitmap scaled only at blit time. `src_w`/`src_h` and `dst_w`/`dst_h` for a laid-out glyph equal the cell.
- ASCII 32..126 is supported. Any other byte makes `osd_text_validate` / layout / draw return -1 and write nothing (no `?` substitution). Empty text is valid and draws nothing.
- `font_name` NULL or `"builtin"` rasterizes the public-domain 8×8 bitmap (font8x8, CC0) with nearest-neighbor scaling into the cell. Any other name uses FreeType when the library is present and a font file actually matches (fontconfig, else Liberation under `/usr/share/fonts/liberation`). A miss falls back to the built-in atlas (`OsdTextAtlas.raster == 0`) and still honors the size. Fonts are not vendored. Liberation is OFL-1.1, used from the system path only.
- Pen advance is one cell per byte (monospace), including spaces. Spaces emit no blit. Bounds are the half-open box `[x, x + nchars * cell) × [y, y + cell)`.
- CPU and HIP RGB blend is `fa = alpha * coverage/255`, `channel = (unsigned char)(dst * (1 - fa) + src * fa)`. Coverage 0 skips the pixel. The alpha channel is left unchanged. Background, when requested, is the same blend with coverage 1 over the half-open bounds, then glyphs. Drawing clips to the frame; coordinates may be negative or past the edge.
- The atlas cache is keyed by font name and size. A second draw of the same key does not rasterize again (`osd_text_atlas_rasters` stays flat). A size change rasters a new atlas. `osd_text_cache_reset` drops the cache and the counter.
- `osd_gpu_draw_rgba_device` blends into an already-resident RGBA device buffer (`pitch` is the byte stride, multiple of 4). It must not H2D or D2H the frame. The glyph atlas is uploaded once per `(device, font, size)`. `osd_gpu_draw_rgba` still copies a host frame and counts those bytes. Counters live in `OsdGpuXferStats`: `atlas_h2d_bytes`, `frame_h2d_bytes`, `frame_d2h_bytes`, `atlas_uploads`. `osd_gpu_xfer_reset` zeros them and frees device atlases.

## Verification

- `osd_text` always runs (sizes, ink extents, multiple strings, clip, color/alpha, unsupported text, invalid font fallback, atlas reuse).
- `osd_gpu_text` uses HIP device 0 (`HIP_VISIBLE_DEVICES=0`). SKIP only when no HIP device. It draws into a `hipMalloc` buffer, checks frame H2D is 0 on the second draw, atlas upload counters stay flat then rise on a size change, and matches `osd_text_draw_rgba` within 2 levels with at least one solid glyph pixel exact.
- Also keep `nvdsosd` and `nvdsosd_gpu` green.
- GPU runs take `flock /tmp/grok-goal-3dc1717ea392/implementer/gpu.lock`.

## Forbidden

Editing files outside the ownership tree. Mirroring the HIP kernel in the test instead of the blend formula above. Linking closed-set binaries.
