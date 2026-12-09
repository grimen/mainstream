# Packet #1004 — Converter-owned HIP completion waits

**Issue:** #1004
**Branch:** `packet/1004`
**Priority:** P1
**Effort:** L

Continue the user's AMD provider-versus-pipeline goal. Consume packet/1003 at
9b7b537f unchanged as a dependency in an isolated worktree created from main.
Do not edit other packets or historical evidence.

After HIP YOLO decoding removes ~97% of output/metadata time, B8 remains ~965 FPS
versus ~1471–1479 provider samples/s. Skipping inference reaches ~1718 FPS.
An observation records two converter-origin device-wide calls per converted frame:
input nv_va_surface_sync_for_device and hip_launch_convert completion. Over
25,045 calls each, their cumulative waits are 5.90 s and 10.09 s in startup plus
twenty measured/five discarded seconds. Concurrent waits overlap.

Contract:
- Narrow completion waits for converter-owned HIP kernels to their actual stream.
  Reuse a nonblocking stream per scratch owner so unrelated legacy-default work
  is independent as well; retire the owned stream at teardown.
  Preserve pixels, formats, crops, error propagation, scratch/surface lifetime and
  synchronous API completion.
- Preserve public input-coherence behavior. Never remove generic input
  synchronization based only on memory type or pointer equality. Any further
  producer-specific narrowing needs explicit completion proof and tests.
  The converter's private VA import can carry a current-call readiness flag only
  after producer vaSyncSurface and its private linear copy complete. Keep the
  cache serialized and the read-only borrow retained through HIP completion;
  unsupported/uncached/error cases and all generic callers retain input sync.
  A failed generic input synchronization rejects the conversion (it was ignored
  before): the frame entry falls back, the element's device path errors.
- Tests before implementation: unrelated nonblocking work must not be waited on
  by the converter's own completion; owned work must finish before publication or
  reuse; a failed wait must not expose stale output. Preserve existing native
  numerical, layout and format tests.
- Run controlled matched diagnostics before sustained acceptance runs. Report
  residual input-coherence costs honestly. No provider-interface, frozen header or
  seam changes. Independent cross-family review is required before merge.

Ownership:
- src/libs/gstelements/videoconvert/**
- tests/libs/gstelements/videoconvert/**
- tests/perf/converter_stream_parity/**
- docs/perf/converter-stream-parity.md
- This packet and patches/issue-1004-converter-stream.patch if upstream edits need a record.

Verification: native contract regression, relevant converter CTests, controlled
on/off comparison with identical model/GPU/effective batch and source closure;
local linker/boundary checks with pre-existing failures explicit. One HIP workload
at a time; no native CPU builds during timed measurements. Use local checks, not
Actions, as referee.

Never edit includes/, provider.h, nvbufsurface_va.h or unrelated runtime trees;
no closed NVIDIA implementation inputs. PR targets main with Closes #1004 and
Refs #55. Keep the issue, PR and project grimen/4 synchronized.
