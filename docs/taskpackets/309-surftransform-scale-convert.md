# Packet 309 — NvBufSurfTransform scale and color conversion on HIP

**Issue:** #309 (child of #169; parity row `NvBufSurfTransform` scale/convert)

**Architect decision:** #537

**Branch:** `packet/309` from current `integration/v0.1`

**Owner:** `@packet-surftransform`; cross-family review by A8 or another non-generator

**Goal:** move this v1 scale/convert leaf from `done · partial` to `done · full` on AMD, with explicit unsupported-format behavior. This is not a claim of byte-for-byte proprietary NVIDIA kernel parity.

## Authority and ownership

Use the frozen public `includes/nvbufsurftransform.h` and `includes/nvbufsurface.h`, `docs/PARITY.md` §1, `docs/research/contracts/PORTING-MATRIX.md`, and the open call-site/op inventory in `docs/research/interop/DESIGN.md` §4 as the contract. The v1 clean-room op set in `docs/audit/CLEANROOM.md` includes NV12/I420/RGBA/BGR conversion, scale, crop, and flip; 10-bit conversion is later work. The packet narrows the scale/convert leaf without changing that public ABI.

The #309 implementation may edit only:

- `src/libs/surftransform/nvbufsurftransform.c`, `transform_hip.cu`, `transform_hip.h`, and their `CMakeLists.txt` for transform-only dispatch/build changes;
- `tests/libs/surftransform/test_nvbufsurftransform.c`, `test_nvbufsurftransform_gpu.c`, new transform-only tests beneath this directory, and its `CMakeLists.txt`;
- this packet only to record a contract clarification approved through #537/A8, never to weaken a failing gate.

The CODEOWNERS tree `/src/libs/surftransform/` and `/tests/libs/surftransform/` establishes review ownership, but it does **not** expand this packet to other files in those trees. Source changes need the in-file change notice and `patches/` entry required by `AGENTS.md` if the touched file is upstream; new clean-room files do not. Request an A8 decision before any further ownership expansion.

## Required contract

### Inputs, formats, and color

`NvBufSurfTransform(src, dst, params)` processes corresponding filled batch entries with scale, source crop, destination crop, and color conversion in one call. The required v1 source and destination set is the 8-bit subset that `NvBufSurfaceCreate` can allocate:

| Family | Required public formats |
|---|---|
| Packed RGB | `RGBA`, `BGRA`, `ARGB`, `ABGR`, `RGBx`, `BGRx`, `RGB`, `BGR` |
| Gray | `GRAY8` |
| Semi-planar 4:2:0 | `NV12`, `NV12_ER`, `NV12_709`, `NV12_709_ER` |
| Planar 4:2:0 | `YUV420`, `YUV420_ER` |

Every ordered pair in this set is a supported scale/convert request on valid host surfaces and on the supported HIP surface path. Respect each format's channel order, pitch, plane sizes, and alpha byte. Copy alpha for alpha-bearing RGB pairs; synthesize opaque alpha when source has none; discard alpha only when the destination has none. For `RGBx`/`BGRx`, output padding byte is 255. `GRAY8` is full-range achromatic intensity; RGB-to-gray uses BT.601 luma and gray-to-RGB replicates the intensity. Chroma downsampling must combine the corresponding luma-footprint samples, including partial edge blocks, rather than take only one pixel.

For YUV, derive BT.601 or BT.709 coefficients and studio/full range from the **actual source and destination enum values**. `_ER` means full range; unmarked 601/709 formats use limited range. RGB ↔ YUV and YUV ↔ YUV, including matrix/range changes, must produce corresponding numeric values. Do not alias the four NV12 variants to one 601-limited interpretation. Use standard normalized 8-bit YCbCr equations (`Kr/Kb` 601 = 0.299/0.114; 709 = 0.2126/0.0722; limited Y = 16..235 and C = 16..240; full Y/C = 0..255), clamp output, and document rounding tolerance in independent test fixtures (at most two 8-bit codes for converted channels). Identical-format, unscaled copy may preserve bytes exactly. Do not use a GPU RGB round trip for YUV identity if it alters pixels.

Every other public color enum, including 10/12-bit, 2020, NV21, 4:2:2/4:4:4, float, and unsupported alpha/gray variants, must return `NvBufSurfTransformError_Unsupported` until separately contracted. In particular, do not interpret `NV12_10LE` as 8-bit NV12. Validate the format pair for every active batch entry before any output write.

### Scale, filter, and crop

- Default/no filter flag and `NvBufSurfTransformInter_Default` use GPU nearest; explicit `Nearest` and `Bilinear` use their named samplers. Sample from pixel centers and clamp taps to the **source ROI**, not pixels outside it. Nearest must have deterministic integer coordinates. Keep identity copies exact.
- GPU `Algo1` is cubic (Catmull–Rom, parameter -0.5), `Algo2` is a supersampling/area filter for downscale and cubic for upscale, and `Algo3` is Lanczos3. These are portable, documented interpretations of the public GPU filter names, not a proprietary coefficient claim. Validate them with independent analytic patterns and demonstrate they are not silently bilinear. GPU `Algo4` is documented as ignored: accept it and use the default nearest sampler. Any unknown enum value returns `Invalid_Params`.
- With no crop flag, use the entire corresponding image. With `CROP_SRC` or `CROP_DST`, a non-null per-entry rectangle must have positive dimensions and satisfy `left + width <= image.width`, `top + height <= image.height` using overflow-safe arithmetic. An invalid/missing rectangle returns `ROI_Error`. A destination crop writes only its covered luma/RGB pixels; bytes outside it remain unchanged. No crop silently expands, truncates, or shifts.
- An explicitly cropped rectangle **on a 4:2:0 surface** with odd origin or extent returns `ROI_Error` unless `ALLOW_ODD_CROP` is set. Full-frame operations on odd-sized allocated surfaces remain valid without the flag. With the flag, honor exact odd source/destination coordinates and ceil-sized chroma planes. For a subsampled destination, only UV cells intersecting the destination crop may change; luma outside the crop and UV cells with no intersection remain byte-identical. Test 1-pixel edge crops and no out-of-bounds access. The flag does not excuse an out-of-bounds rectangle.
- `FLIP` and the public eight rotation/flip values remain valid in this transform path; test them in combination with crop and non-square scale. `NORMALIZE` stays `Unsupported` under the current public interface. Unknown flag bits return `Invalid_Params` rather than being ignored.

### Batch, memory, errors, and dispatch

- `src`, `dst`, `params`, and their surface lists must exist. Require `src.numFilled <= src.batchSize` and `src.numFilled <= dst.batchSize`; `numFilled == 0` is a successful empty batch and must not transform unfilled slots. Reject other invalid counts and mismatched per-entry dimensions/memory with `Invalid_Params`. Set `dst.numFilled` to the number successfully transformed only on success (zero for an empty batch). Validate **all** active entries, formats, flags, rectangles, and GPU ordinal before writing any destination entry so a later invalid slot cannot leave an earlier slot modified.
- `Compute_GPU` requires an available HIP device and successful HIP dispatch on the requested `gpu_id`, including device-resident/VA-DMABUF surfaces. Missing device, import, launch, copy, or synchronization failure returns `Execution_Error` (or `Unsupported` for an explicitly unsupported memory/format combination); it must never silently report host success. Do not copy device-resident surfaces through host memory to conceal a failed HIP/VA path. `Compute_Default` may use the host for mappable SYSTEM surfaces when HIP is unavailable; if it chooses HIP and HIP execution fails, report the failure. `Compute_VIC` remains `Unsupported` on AMD. Honor the caller's stream without returning completion before the sync API contract is satisfied.
- Null or inconsistent parameters and unknown compute/filter/flip enums return `Invalid_Params`; invalid crop returns `ROI_Error`; unsupported format/operation returns `Unsupported`; a runtime path failure returns `Execution_Error`. Keep return codes from the frozen header. Preserve `NvBufSurfTransformAsync`/sync-object behavior for this operation; its separate API leaf is already complete, so do not redesign it.

## Verification, written before implementation

First add contract tests from the two frozen headers and the v1 op matrix, then run them against the current implementation and record the expected failures. Do not derive assertions from the eventual kernel or mirror its helper functions. Use hand-calculated channel-order pixels, BT.601/709 limited/full YCbCr fixtures, odd crop sentinels, exact nearest maps, analytic gradients/checkerboards for filters, and independent batch/error cases. Test every named format as input and output; use a pairwise covering table for conversions plus targeted range/matrix cross-conversions rather than 15×15 duplicate fixtures. Run sanitizer bounds tests for overflow and odd-ROI cases.

Required local gates after implementation:

1. Configure and build with HIP enabled for `gfx1100;gfx1103`; run the transform host and HIP-targeted unit tests. A HIP target that is absent from the build is a failed gate.
2. Run the full local `ctest --test-dir build --output-on-failure`, `sh tools/linker-oracle.sh build`, `python3 tools/check-link-edges.py src/ docs/audit/CLOSED-SET.md`, and `git diff --check`. Run `just lint` for changed additive paths; follow `AGENTS.md` on upstream files. Ordinary unrelated CTest skips must be reported, never treated as evidence for this packet's GPU acceptance.
3. Add a non-skipping hardware mode to the transform GPU test executable: `test_nvbufsurftransform_gpu --require-device <ordinal> --expect-arch <gfx>`. Run this **mandatory, explicit** gate separately on each real AMD device, with `<gfx>` set to `gfx1100` for Navi 31 and `gfx1103` for HawkPoint. Query HIP device properties inside the test and fail on ordinal/name/architecture mismatch. Each run must use `Compute_GPU` and the selected ordinal, exercise device-resident allocation/import and GPU scale + color conversion, verify readback against independent fixtures, test failure/no-host-fallback, and assert the requested GPU actually executed. Include crop, batch, and at least nearest, bilinear, cubic, supersampling, and Lanczos in the combined hardware matrix. Record device name, GFX target, command, and result. A CTest `SKIP`, missing ROCm, missing device, unavailable HIP/VA import, wrong GFX target, or host-only pass fails this gate. Do not call this leaf `done · full` or merge as complete while either device gate is unavailable.

## Done criteria and exclusions

All required format and contract cases pass on host where applicable and on both AMD GPUs; local unit, linker-oracle, boundary, lint, and hardware gates pass; no test relies on proprietary binaries; and cross-family review approves the implementation. Open a PR against `integration/v0.1` with `Closes #309` and `Refs #55`; synchronize issue/PR/board state on start, PR, merge, close, or blocker. A reviewable draft PR may expose a real remaining hardware blocker, but it cannot claim `done · full`.

Do not edit `includes/`, either frozen seam header, `docs/audit/CLOSED-SET.md`, or unrelated CODEOWNERS trees. Do not read or derive behavior from EULA binaries, reopen any cited closed packet, duplicate #279–#283, or touch `Composite`, `CompositeAsync`, `CompositeBlend`, or multi-input blend behavior owned by #310/#311/#312. Do not broaden this packet into nvvideoconvert, NvBufSurface allocation/interop, fisheye/warp/LUT, or 10/12-bit implementation. If a prerequisite outside this ownership tree is broken, open an A8 issue and keep #309 honestly blocked rather than editing another owner's files.
