# Packet #982 — Bounded two-slot nvinfer overlap

**Issue:** #982  
**Branch:** `packet/perf-nvinfer-overlap`  
**Priority:** P1  
**Effort:** XL

## Contract

Implement Phase 4.3 of `OPTIMIZATIONS_1.md` for supported device-resident primary batches:

- Use at most two independently owned engine/provider slots to overlap earlier inference with later upstream work/preprocessing.
- Retain each source `GstBuffer` and surface lease until preprocessing completes.
- Publish each buffer only after its metadata is complete, in original input order.
- Bound admitted and in-flight batches to two; apply backpressure instead of dropping primary work.
- Preserve partial batches, numerical output mapping, errors, cancellation, flush/EOS, and clean teardown.
- Serialize custom parser calls unless reentrancy is established.
- Keep synchronous `provider_run` and all frozen interfaces unchanged.

The existing secondary-classifier worker is not a primary-overlap implementation. Do not attach metadata from a worker after the current in-place transform has already published its buffer. If safe overlap cannot be implemented within `GstBaseTransform` semantics, change the packet architecture explicitly rather than introducing a metadata race.

## Ownership

- `src/libs/gstelements/nvinfer/gstnvinfer.c`
- `src/libs/gstelements/nvinfer/nvinfer_engine.c`
- `src/libs/gstelements/nvinfer/nvinfer_engine.h`
- `src/libs/gstelements/nvinfer/nvinfer_overlap.c`
- `src/libs/gstelements/nvinfer/nvinfer_overlap.h`
- `src/libs/gstelements/nvinfer/CMakeLists.txt`
- `tests/libs/gstelements/nvinfer/test_nvinfer_migraphx_device.c`
- `tests/libs/gstelements/nvinfer/test_nvinfer_overlap.c`
- `tests/libs/gstelements/nvinfer/nvinfer_test_parse_slice.cpp`
- `tests/libs/gstelements/nvinfer/CMakeLists.txt`
- `docs/taskpackets/982-nvinfer-overlap.md`

Do not edit `includes/`, provider interfaces, unrelated elements, or secondary-classifier behavior.

## Tests first

Derive tests from nvinfer buffer/metadata ordering and provider lifetime contracts:

- Distinct inputs produce outputs attached to their own frames in input order, including varied completion timing.
- At most two batches are admitted/in flight; a third applies backpressure without being lost.
- Buffer/surface leases remain valid through preprocessing and output publication.
- Partial batches, provider failure, flush/EOS, and stop drain or cancel correctly without use-after-free.
- Existing synchronous primary/secondary and tensor-metadata behavior remains correct.

No FPS assertions or sleeps in unit tests.

## Verification gate

- Focused nvinfer/provider/mux tests on RX 7900 XT, serially for GPU tests.
- Demonstrate overlap and throughput benefit beyond measured run variation.
- Measure matched-offered-load latency separately from maximum throughput.
- B1/B4/B8/IOU regression benchmarks and sustained execution with bounded resources and clean teardown.

## Done criteria

Ordering, lifetime, backpressure, and EOS tests pass; measured overlap is beneficial without unacceptable latency/resource regressions; the PR contains `Closes #982` and `Refs #55`; issue #982 and Projects V2 are synchronized.

## Result

> Publication, the handling of batches that do not fit, and second-engine
> start-up described in this section were changed after review. Where they
> differ, "Review corrections" at the end of this packet is current.

Supported primary batches below eight now use two independently owned engine/provider slots. Workers finish inference and metadata before signaling readiness; only the streaming thread publishes, oldest first, with at most two admitted buffers and one-batch lookahead. Submission consumes ownership on every path. EOS drains accepted buffers, flush interrupts waits without a spurious pipeline error, stop joins workers before closing engines, and all custom parser calls are serialized.

Batch eight initially regressed from about 145 to 59 aggregate FPS under two concurrent engines, so configured batches of eight or more conservatively retain synchronous execution. This restored B8 to 146.29 FPS. Smaller batches retain overlap; B1 improved from about 160 to 166 FPS, while B4 and IOU remained within normal variation.

Validation on RX 7900 XT:

- Scheduler tests pass for forced reversed completion, bounded concurrency, single-buffer EOS drain, flush-woken admission, occupied-slot stop, and downstream error/admission cleanup.
- `nvinfer`, `nvinfer_functional`, `nvinfer_custom_parser`, `nvinfer_device_surface`, `nvinfer_overlap`, and real `nvinfer_migraphx_device` all pass on the final code.
- Codex `gpt-6.1-sol` xhigh approved the final diff after its flush/EOS finding was fixed.
- Thirty-second cells completed cleanly with zero Mesa errors: B1 166.37, B4 146.18, B8 146.29, and B4+IOU 145.91 aggregate FPS.
- The overlap binary completed 300 seconds at B1 with 165.467 FPS over the last 30 samples, zero Mesa errors, and clean teardown. Second-half RSS varied by 12 KiB, VSZ by 6,144 KiB, and FD stayed at 57.
- Evidence: `/home/jonas/Dev/mainstream/.cache/benchmarks/20261202-040128/amd/n1_b1_tracker0/run984*` on `amd-test-host`; regression evidence is in each cell's `run983*`.
- The benchmark launcher now derives `GST_PLUGIN_PATH` from the application build directory. A corrected async-only B1 smoke run also passed at 160.29 FPS with zero Mesa errors.

New scheduler/test files pass direct clang-format checks and the link-boundary guard is clean. No frozen interface changed.

## Sustained acceptance correction

The subsequent three-run acceptance matrix disproved the short B4/IOU result:
both could stop all-source progress after 40–108 seconds. A debugger run found
idle inference workers and a terminated mux producer rather than GPU deadlock.

A deterministic RX 7900 XT regression now runs full, two-sample, one-sample,
and full fixed-capacity batches through the custom parser. Before the fix,
the one-sample case failed at batch output processing and omitted detection
and tensor metadata. A fixed-B output was incorrectly rejected merely because
only one actual sample was eligible. The corrected path slices its batch axis
and parses only actual frames; squeezing remains limited to B1 programs.
Worker inference failures also post an explicit application error instead of
leaving a silent producer stop. Scheduler tests cover failed-provider draining,
rejected admission, and exactly-once cleanup.

The failing GPU regression was observed before implementation. After the fix,
all six focused nvinfer, scheduler, custom-parser, device-surface, functional,
and real MIGraphX tests pass. Sustained and short-loop revalidation remain
required; the earlier short measurements do not establish parity or close
the acceptance packet.

## Current-main integration

The optimization chain is now based on `origin/main` at `4cdc3522`, rather than
the stale local main. Newer typed-output handling, tracker fallback behavior,
and checked legacy synchronization are preserved. A proper Git checkout on the
AMD host replaces the earlier source copy nested inside another repository.

The secondary-crop custom-parser assertion also fails on a clean `4cdc3522`
checkout; it is a pre-existing gate failure, not introduced by this packet.
The rebased application builds with the host ROCm include/library environment
and a GCC 16 compatibility flag for the frozen-header linkage warning.

The independent-context GPU test establishes separate numerical references and
checks both contexts concurrently. Supported primary batches no longer use the
global legacy inference guard; custom parsers retain their own serialization.
Both device programs are prepared sequentially before worker admission, using
retained input capacity, so cold program/cache preparation does not race.
Explicitly pooled tensor metadata retains synchronous execution because its
pool may also be released by downstream threads.

A deterministic repeated-stop/restart test exposed stale worker sentinels:
stopping an already stopped scheduler queued stop jobs for nonexistent workers.
The new test timed out before the fix and now passes. Stop is idempotent, and
occupied-slot tests wait for observable cancellation before releasing a blocked
provider, removing an invalid scheduling assumption in the original test.

Both the scheduler and real concurrent-context GPU tests pass on these changes.
Fresh performance, sustained resource, and matched-load latency verification on
the rebased implementation remain required before acceptance.

## Release measurements and stage diagnostics

The earlier AMD application/plugin builds used Debug (`-g`, no optimization).
They remain diagnostic history. A separate Release build of `7b2fd0b1` passes
the five focused nvinfer, functional, device-surface, scheduler, and real-device
tests. Fresh three-run short measurements record compiler settings and binary,
source, model, and compiled-cache hashes; they are not the sustained gate.

`MAINSTREAM_NVINFER_TIMING=1` enables one aggregate summary per primary engine
at shutdown: calls/samples/failures plus preprocessing, preprocessing wait,
provider execution, metadata processing, and release elapsed microseconds.
These are inclusive elapsed stage costs in each context, not pipeline latency;
overlapping contexts must not be summed as process wall time. Device-program
preparation and initial retained-input allocation are outside these counters.
The normal path emits no summaries and takes no timing clock readings.

Shared diagnostic fields use atomic accesses. A reader/writer guard permits
independent primary slots together while keeping legacy frame/object work
exclusive against primary work, preserving the previous protection for shared
legacy callbacks. Custom bbox parsers retain their additional serialization.
The device test also exercises a primary context alongside legacy inference
and checks numerical isolation and exact provider-call accounting.
All five focused Release tests pass with timing enabled (13.08 seconds),
including the mixed-context test. The link-boundary guard remains clean.

`MAINSTREAM_NVINFER_OVERLAP=0` is a diagnostic control that retains the
synchronous primary-batch path with the same model, batch, and metadata work.
It supports direct overlap-on/off comparisons without changing the workload
to tensor-metadata output or a different inference capacity.

After the separate VA processing-state fix, the previous B8 policy needs a
fresh comparison: its original regression was measured under the older Debug
frontend bottleneck. `MAINSTREAM_NVINFER_OVERLAP=1` explicitly permits a B8
diagnostic; unset still keeps the conservative B8 synchronous default, and
capacities above eight remain excluded. Before changing this control, the
real-device numerical test was extended to two independently owned padded-B8
programs. It passes (15.18 seconds including the other device cases).

## Review corrections

These supersede the earlier sections where they differ. None of them has been
run on hardware yet; see "Still to run" below.

**Batches the batched path cannot take.** Overlap is the default for every
full-frame primary with `batch-size` below eight, so a buffer the batched path
refuses must behave as it did before overlap existed. The element now asks
`nvinfer_engine_primary_batch_eligible()` before handing a buffer to a slot.
A buffer with more frames than `batch-size` (for example `nvstreammux
batch-size=4` into an nvinfer left at `batch-size=1`), with an empty frame
list, or with a frame outside the filled surface entries is not overlapped:
older overlapped buffers are drained first, then the buffer takes the
synchronous path and its per-frame fallback. If an eligible batch still fails
inside a slot (allocation, preprocessing, provider, output shape), the slot
runs the same per-frame fallback on its own engine; only a per-frame failure
posts an element error. A refused batch no longer reports the failure reason
of an earlier call.

**Publication.** A dedicated publisher thread pushes each finished buffer,
oldest first, as soon as it and every older buffer are complete. A buffer no
longer waits for the next input or a serialized event, so a stalled source
cannot hold the last inferred buffer, and the element adds its inference time
but no inter-buffer interval. Slot workers never push, so a slow downstream
does not occupy an inference slot. A buffer stays admitted until its push
returns: the two-buffer bound is unchanged and a blocked downstream still
applies backpressure. Downstream of nvinfer, overlapped buffers therefore
arrive on the publisher thread and all other buffers on the streaming thread,
never concurrently. A push that fails latches its flow; the next submission,
drain, or serialized event reports it. The element still answers no LATENCY
query, as before this packet.

**Hand-off to the slot.** `transform_ip` only prepares an overlapped buffer.
`generate_output` submits it after the base class has released its own
reference, so the publisher never pushes a shared buffer, and reports "no
output" instead of `GST_BASE_TRANSFORM_FLOW_DROPPED`. The base class therefore
no longer counts overlapped buffers as dropped or marks the next buffer it
pushes itself (interval skip, fallback) as `DISCONT`.

**Second engine.** The second engine is opened and warmed when the first
device-resident buffer arrives, not at `start()`. A pipeline that only delivers
host memory never pays for it. The cost moves to the streaming thread: the
first device buffer waits for the second engine to open and both programs to
warm. Changing the engine at run time stops overlap; the next device buffer
starts it again.

**Events.** A serialized event that cannot be forwarded because an earlier
push failed fatally is released, and one element error is posted per failure
rather than one from the slot and another from the event. Downstream `EOS` or
flushing is not treated as an error.

**Not changed: device-wide preprocessing wait.** `nvinfer_preproc_hip_synchronize()`
waits for the whole device and the preprocessing kernels run on the default
stream (`nvinfer_preproc_hip.cu`, outside this packet's ownership). With two
contexts active, one slot's preprocessing wait can include the other slot's
provider execution. This bounds the achievable overlap, may be related to the
batch-eight regression, and means the `MAINSTREAM_NVINFER_TIMING`
preprocessing-wait counter is not preprocessing time alone. Moving
preprocessing to a per-context stream needs a decision by the owner of that
file and a measurement.

**Tests.** `test_nvinfer_overlap.c` now states the scheduler contract:
completion-driven ordered publication with no further input, non-concurrent
publication, backpressure from a blocked downstream, and a latched downstream
flow. `test_nvinfer_migraphx_device.c` gains element-level cases through the
real element and its pads (order and per-buffer output, publication without
further input, EOS after all buffers, oversized and empty batches through the
per-frame fallback, interval skips, flush restart, no `DISCONT`, every buffer
released once), an engine case for eligibility and the failure reason, and a
partial-batch parser case that uses a fixture parser
(`nvinfer_test_parse_slice.cpp`) recording the output sample each call was
given, compared against a parser-free single-frame reference.

**Diagnostic controls.** `MAINSTREAM_NVINFER_OVERLAP=0` keeps the synchronous
primary path; `=1` additionally allows overlap at `batch-size=8`; unset
overlaps below eight only. `MAINSTREAM_NVINFER_TIMING=1` prints per-engine
stage totals at shutdown.

**Still to run on the RX 7900 XT.** Only the scheduler test was run for these
corrections (CPU). Required before acceptance: the full nvinfer CTest set,
serially for GPU cases, in particular `nvinfer_migraphx_device` (all new
element-level, eligibility and parser-slice cases), `nvinfer_overlap`,
`nvinfer_functional`, `nvinfer_device_surface`, `nvinfer_custom_parser`; a
pipeline with `nvstreammux batch-size=4` into nvinfer `batch-size=1`; then the
B1/B4/B8/IOU throughput cells, the sustained run, and matched-load latency,
because publication now happens on another thread and the second engine
starts at the first buffer.
