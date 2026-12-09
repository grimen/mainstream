# Packet #986 — Reuse VA processing state

**Issue:** #986  
**Branch:** `packet/perf-va-vpp-reuse`  
**Priority:** P1  
**Effort:** L

## Contract

Continue Phase 3 of `OPTIMIZATIONS_1.md`. The measured Release decode-only
stage reaches 1257.966 buffers/s; decode plus VA-to-NVMM conversion reaches
242.691 buffers/s on RX 7900 XT. These are thirty-second stage diagnostics.
`copy_va_to_linear_dst` currently creates and destroys VA processing state
for each frame.

- Retain bounded VA config/context/parameter-buffer state across fixed-display,
  fixed-geometry linearization calls.
- Refresh decoded pixels for every call and complete VA writes before HIP reads.
- Preserve existing surface allocation ownership and serialized VA/HIP access.
- Handle display/geometry changes, failures, uncached calls, and teardown without
  leaking VA resources or retaining stale state.
- Keep all frozen interfaces unchanged and introduce no host pixel-copy fallback.

## Ownership

- `src/libs/gstelements/videoconvert/convert_vpp.c`
- `src/libs/gstelements/videoconvert/convert.h`, only if a private interface is needed
- `tests/libs/gstelements/videoconvert/test_nvvideoconvert_gpu.c`
- `tests/libs/gstelements/videoconvert/CMakeLists.txt`
- `docs/taskpackets/986-va-vpp-reuse.md`

Do not edit other elements, frozen headers, surface ownership, global
serialization, or upstream/NVIDIA trees. This branch is stacked on PR #983,
whose dependency chain is based on `origin/main` at `4cdc3522`.

## Tests first

Use the public VA lifecycle and converter pixel/readiness contracts. Observe
VA API creation/destruction through linker wrappers, not implementation counters.
Warm fixed-geometry calls must create no additional processing contexts/configs;
changing decoded frames must deliver refreshed pixels. Cover geometry/display
changes, failure cleanup, and teardown. No sleeps or FPS assertions in unit tests.

## Verification gate

- Native CPU/HIP/VA converter tests, serial GPU execution on RX 7900 XT.
- Link-boundary guard.
- Repeated Release decode/conversion diagnostics with source, binary, config,
  and command provenance; improvement must exceed observed spread.
- B1/B4/B8/IOU/N16 regression diagnostics, then sustained/resource checks.

## Done criteria

Correctness, bounded ownership, cleanup, and measured benefit are established;
the PR targets `main`, contains `Closes #986` and `Refs #55`, and issue/PR/project
4 states are synchronized. A stage improvement does not establish parity or
close the separate sustained acceptance packet.

## Validation so far

The first native fixture attempt skipped because `appsink` is absent on this
host. The corrected core-`fakesink` handoff fixture executed and failed exactly
the three warm-state creation checks before implementation; changing-pixel,
geometry, failure/retry, and teardown checks passed.

The implementation retains one VA config, context, and parameter buffer per
cache, updates the source surface through the mapped parameter buffer, and
waits for destination completion before returning. It recreates state on
display/geometry changes and invalidates it on processing failure. The
uncached path uses transient state. A retained `GstVaDisplay` keeps the VA
connection alive until processing-state cleanup.

Driver assumption: the retained context is created without render targets and
receives its destination per submission. Only Mesa radeonsi (RX 7900 XT) has
been exercised. A VA driver that requires render targets at context creation
would fail the direct import and take the element's existing host path, or
return a flow error when `MAINSTREAM_545_HARDWARE=1`.

Both native converter tests pass after implementation (0.96 seconds total).
Repeated baseline conversion-stage rates are 235.639, 238.062, and 229.936
buffers/s. Post-change performance and application/resource regressions remain
required; these correctness results do not establish parity.

Post-change conversion-stage runs reach 1149.266, 1157.398, and 1155.693
buffers/s with the same graph/tool/clip and Release settings: a 4.9x median
stage gain beyond the baseline spread. Every measured interval progresses;
the faster graph also completes three successful file-loop seeks per run.
The full application builds. Additional cached-processing failure/retry and
uncached-path checks pass; both converter tests pass in 0.95 seconds and the
link-boundary guard is clean. Pipeline carry-through and resource verification
remain required.

Review follow-up: the lifecycle checks run as their own CTest case,
`nvvideoconvert_gpu_va_state_lifetime`, which reports a skip when the VA
fixture elements or VA development packages are absent instead of passing
without coverage. It also changes geometry alone (second decode on the same VA
display) and display alone (same geometry on a new display). The element takes
its existing VA/HIP lock around cache release at finalize; that is a small
edit in `gstnvvideoconvert.c`, outside the ownership list above, because the
lock is private to that file.
