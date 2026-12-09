# CPU interface timing regressions (#1013)

Baseline: the 16 failures in the source-verified #1010 R5 cohort, using NVIDIA DeepStream 9.1 on the same host and pinned image. The >=5% warning and >=10% failure limits remain unchanged. Timing failures are performance defects to investigate; semantic errors and unmeasured interfaces remain separate failures of acceptance.

## Status of the evidence

No timing evidence is committed for these fixes. The first recorded run (R12, measured at `c33900c0`) was removed before merge: it predates the timer correction and the review fixes, and its samples included a map of NVIDIA library exports, which the clean-room rule forbids committing. A fresh paired run on the NVIDIA host is needed before any interface is called fixed.

## Sources of overhead

These are AMD-side speed-ups. Nothing here is derived from NVIDIA's binaries; NVIDIA DeepStream was run only as a black-box timing reference (AGENTS.md rule 6). Where a speed-up changes observable behaviour, the change and its cost are stated below and in the contract docs.

- Metadata pool acquire/release freed and reallocated GList links even when reusing the same element. Reuse now moves the existing link. Large display metadata clear/copy now go through libc's CPU-dispatched routines. Display metas are cleared when they return to the pool instead of on acquire, while their storage is still hot, and the display pool preallocates two per frame. An acquired display meta is still zero; a write through a pointer kept after removal is not wiped (`docs/research/contracts/META-MODEL.md` §2.1).
- Frame/object-list copies allocated a hash table even with no parent links. Parent remapping now allocates it only when needed. Parent-bearing copies keep the map and deep-copy behaviour.
- Surface destruction searched all live allocations. The private live registry now has predecessor links for constant-time removal. Failed construction before registration leaves other live batches untouched; a fault-injection regression checks this. This is a private layout change, covered by the existing layout-size ownership discriminator; no public or seam headers change.
- The three latency switches are read from the environment once, at the first call, and cached. With measurement off, each buffer pays one cached check and nothing else. Setting the variables after the first latency call has no effect (`src/libs/gst_helper/HIDDEN-API.md`); in-tree apps set them while building the pipeline, before any latency call.
- Transform session getters took a pthread mutex. The session is now per thread, read without a lock. The header (`includes/nvbufsurftransform.h:309-312`) states no thread scope, and Apache nvinfer and dsexample describe the session as applying to "conversions executed in this thread". A session set on one thread does not apply to another; every in-tree caller sets it on the thread that transforms.
- `nvds_log_open` and `nvds_log_close` no longer reconnect: the process-wide syslog connection opens once, at the first message (`pthread_once`), and stays open. Syslog lines no longer carry the process ID. `nvds_log` passes message arguments once to `vsyslog`, with category percent signs escaped as data; `%n` formats keep the caller's original format and message-only counter semantics.
- Batch-size query access and reference timestamp creation repeatedly interned fixed strings and repeated query/structure lookups. Fixed field and name quarks are now initialized once. The batch-size setter checks the query name read-only before taking the writable structure, so another element's custom query is never modified or required to be writable.

## Verification

The R5 performance failures preceded implementation. Public-behaviour checks cover zero-on-acquire after a write through a stale display-meta pointer, independent copied metadata lifetime and parent remapping, query rejection (including shared and structure-less custom queries), latency switches exported and unset at runtime, session set/get/reset with consistent snapshots under a concurrent writer, and logger close/reopen applying new options. Each new check was derived from the header or contract text cited above, not from NVIDIA observations. The checks for display reset, query rejection, latency switches and logger reopen fail against the earlier revision of this branch. No GitHub Actions result is used as a gate.

## Measurement correction

The session fixture previously produced unequal empty timer intervals: roughly 12 ns in the NVIDIA process versus 23 ns in the candidate process. A 250 ms CPU-only warm-up made those intervals agree at about 12 ns. Every client now performs the same warm-up before calibrating and sampling, and records `serial` and the actual `cpu_warmup_ns` in each raw observation; the warm-up itself is never subtracted. Clock-pair calibration is the one from #1010 (`docs/perf/interface-regression.md`): clients built on `bench_driver.h` subtract `timer_pairs * timer_overhead_ns` from `raw_elapsed_ns`, and the auditor checks that arithmetic. The batch-only metadata client uses one clock pair per window and records no calibration. When a collection claims the warm-up, the auditor rejects a sample with a shorter warm-up, and a serial sample without a positive `timer_overhead_ns`. For serial fixtures, the gate marks a row invalid when either side's calibration is missing or the two sides' mean calibrations differ by 10% or more; that is invalid evidence, never a pass. NVIDIA output digests stay report-only (`output_difference`) and never decide a row. The requested interface thresholds remain unchanged.

The calibrated profile supersedes the earlier process-startup profile; do not treat cross-profile nanosecond differences as an exact before/after speedup. Runtime changes, CPU state and measurement quality are all material. The original 16 interface IDs remain the acceptance set. Creation/destruction and a full display lifecycle are checked to expose moved costs. Whole-SDK errors and missing coverage from #1010 remain outside this fix packet.

The repository linker oracle still reports the three pre-existing version exports in `nvds_meta` as absent from its older symbol golden. This packet adds/removes no public API symbols. The supplied boundary checker reports zero scanned build files in this CMake tree; it is not evidence of comprehensive CMake edge coverage. Production link dependencies are unchanged.


## Re-collecting

`gate.py` now takes `--only <interface>` (repeatable) and `--scope <text>` and records the selection in its report; a focused run must use those.
