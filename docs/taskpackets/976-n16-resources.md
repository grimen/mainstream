# Packet #976 — N16 32-bit GPU resource exhaustion

**Issue:** #976  
**Branch:** `packet/perf-n16-resources`  
**Priority:** P1  
**Effort:** L

## Contract

Diagnose and fix sustained N16/B16 MESA 32-bit allocation failures without changing frozen headers or the public provider ABI:

- Measure live NvBufSurface batches and VA/HIP import behavior during sustained N16 execution.
- Distinguish unbounded surface ownership from churn inside bounded pools and from inherent active-set footprint.
- Keep live mappings, descriptors, file descriptors, and process memory bounded after warm-up, with clean teardown.
- Preserve 16-source progress, pixels, map parameters, output lifetime, and the earlier correctness fixes.
- Use capacity four as a conservative fallback for requested batches above eight while larger fixed batches hang; preserve supported B1/B4/B8 capacities.
- Do not hide the failure by increasing system limits or claiming a short-run pass.

## Ownership

- `src/libs/surface/nvbufsurface.c`
- `src/libs/gstelements/nvinfer/nvinfer_engine.c`
- `src/libs/surface/nvbufsurface_va.c`
- `src/libs/surface/nvbufsurface_priv.h`
- `src/libs/gstelements/videoconvert/gstnvvideoconvert.c`
- `src/libs/gstelements/videoconvert/convert_vpp.c`
- `src/libs/gstelements/mux/gstnvstreammux.c`
- `tests/libs/gstelements/mux/test_nvstreammux_batching.c`
- `src/libs/infer/providers/migraphx/provider_migraphx.c`
- `src/libs/infer/providers/migraphx/mgx_api.h`
- `tests/libs/infer/providers/migraphx/test_provider.c`
- `tests/libs/surface/test_nvbufsurface.c`
- `tests/libs/gstelements/videoconvert/test_nvvideoconvert_gpu.c`
- `tests/libs/gstelements/nvinfer/test_nvinfer_migraphx_device.c`
- `docs/taskpackets/976-n16-resources.md`

Do not edit `includes/`, `nvbufsurface_va.h`, provider, mux, or unrelated files.

## Tests first

Derive tests from surface creation/destruction and converter ownership contracts:

- Live-batch counts return to the same value after equivalent create/destroy cycles.
- Recurring VA inputs and outputs with changed pixels do not increase live batches after warm-up.
- In-flight output and exported-memory references prevent premature reuse; final teardown releases all cached entries.
- A 16-output held batch does not force unbounded wrapper creation after release.

No FPS assertions or sleeps in unit tests.

## Verification gate

- Focused surface, converter, and mux tests on the RX 7900 XT.
- Native gates on the AMD host, serially for GPU tests.
- Record live batches, VSZ, RSS, FD, and MESA errors during N16/B16.
- Complete a 300-second N16/B16 run with bounded post-warm-up resources and clean teardown.

## Done criteria

The growing resource is identified, regression and focused tests pass, the 300-second N16/B16 run and resource evidence are recorded, the PR contains `Closes #976` and `Refs #55`, and issue #976 plus Projects V2 are synchronized.

## Result

VA-backed external HIP mappings in native converter outputs exhausted Mesa's 32-bit address space through recurring allocation and mapping churn. Native non-DMABUF outputs now use contiguous HIP allocations. Device-only surfaces implement CPU mapping with bounded per-plane host shadows, nested map modes, explicit synchronization, rollback, and destruction writeback; DMABUF outputs retain VA-backed export.

Validation on the RX 7900 XT:

- 22 focused surface/converter/mux/nvinfer tests passed serially; HIP-only `nvbufsurface` and `surface_header_oracle` passed; boundary guard was clean. Codex `gpt-6.1-sol` xhigh approved the final diff after its findings were fixed.
- The exact approved binary completed a 300-second N16/full-mux-B16 run (`run42`) with all 16 sources progressing, 7.033 FPS/source (112.533 aggregate) over the last 30 samples, zero Mesa errors, and clean teardown.
- Second-half RSS ranged 1,276,644–1,282,104 KiB; VSZ ranged 23,997,380–24,312,892 KiB; FD count stayed at 717. Opt-in live surface logging peaked at 450 and ended at 444 after 18,300 cumulative creates, showing churn inside a bounded pool rather than unbounded ownership.
- Thirty-second regression cells completed cleanly with zero Mesa errors: B1 160.48 FPS, B4 145.89, B8 145.12, and B4+IOU 145.79 aggregate FPS.
- Evidence: `/home/jonas/Dev/mainstream/.cache/benchmarks/20261202-040128/amd/n16_b16_tracker0/run42*` on `amd-test-host`; regression evidence is in each cell's `run976*`.

The full linker oracle still reports pre-existing `gst_helper` and `provider_migraphx` symbol mismatches from dependency commits; the changed surface ABI passes its dedicated oracle. Repository-wide lint is also blocked by the existing Nix clang-format wrapper and `mainstream_app.c` formatting outside this packet; all changed surface/test files pass direct clang-format checks.
