# Packet #984 — Sustained parity acceptance

**Issue:** #984
**Branch:** `packet/perf-parity-acceptance`
**Priority:** P1
**Effort:** XL

## Contract

Complete the final verification in `OPTIMIZATIONS_1.md` and promote the cache-local prototype into a maintained harness under `tests/perf/ds_parity/`.

- Run three complete 300-second measured runs after warm-up for B1, B4, B8, B4+IOU, and N16/full-mux-B16 on NVIDIA RTX 4060 and AMD RX 7900 XT.
- Preserve all-source progress, valid metadata, clean short-loop/teardown, and bounded resources.
- Record raw logs, commands, configuration hashes, structured per-run results, and an environment manifest.
- Evaluate `infer_fps >= 0.8x NVIDIA` on the declared AMD/NVIDIA reference pair, `pipeline_latency_p99 <= 1.5x NVIDIA`, and `zero_copy_ratio >= 95%` independently. Do not substitute pipeline FPS for provider-only `infer_fps`.
- Identify unmet and unmeasured gates explicitly. Do not declare parity from a subset.
- Keep the frozen YOLOv8s series separate from the YOLO11n laptop-vs-desktop baseline.

## Ownership

- `tests/perf/ds_parity/**`
- `docs/taskpackets/984-parity-acceptance.md`

Do not change runtime code or frozen interfaces in this packet.

## Tests first

Derive acceptance-tool tests from `docs/research/BENCHMARK-SPEC.md`:

- Parse per-source throughput, discard warm-up samples, and reject missing/zero-progress runs.
- Require exactly three valid measured runs per cell and report run spread.
- Compute zero-copy from device counters and apply ratio thresholds in the correct direction.
- Distinguish unmeasured provider/latency metrics from failed thresholds.
- Preserve failed and incomplete results rather than filtering them out.

No FPS assertions in unit tests; benchmark results are acceptance evidence, not CTest performance tests.

## Verification gate

- Acceptance-tool unit tests pass.
- The five-cell, three-run, 300-second matrix completes on both runtimes with manifests and raw evidence.
- Short-clip looping remains successful independently of long-run evidence.
- Final analysis names every passed, failed, and unmeasured gate.

## Done criteria

The maintained harness and unit tests land, the sustained matrix and manifest are recorded, the acceptance conclusion is evidence-backed, the PR contains `Closes #984` and `Refs #55`, and issue #984 plus Projects V2 are synchronized.

## Current verification state (2026-12-03)

All available native measurements and independent raw/source audits are complete.
Final `90810df3` reaches 99–165% of the available NVIDIA pipeline FPS across all
five cells; all matched-load p99 and zero-copy thresholds pass. The separate
B16 provider supplement is 1490.70 FPS versus 718.45, with all 11,289,600 values
matching sixteen B1 references. Historical core provenance remains unchanged.

Both targeted 900-second resource follow-ups pass: N16 RSS fluctuates within a
stable observed band, and B8 approaches 1161 MiB after its earlier short rise.
Descriptors/imports/events/pinned capacity remain constant, ownership retires,
and short-loop/finite EOS checks pass. Partial-policy and native tracker/output
component observations are complete with their scopes and overhead explicit.

All 61 maintained harness tests pass in the isolated public-library container
(host: seven dependency skips); thirteen focused native checks pass. Frozen
headers and provider symbols remain unchanged. Existing clean-main golden and
boundary discrepancies stay tracked in #988; no broader gate pass is claimed.

Parity is measured on a declared reference pair, not on equivalent hardware
(owner decision, 2026-12-09): no same-class NVIDIA host is available, so the
pair is declared with `--reference-pair` and checked against the recorded GPU
probes, and every verdict names it. The current pair is an RX 7900 XT desktop
against an RTX 4060 Laptop GPU; the ratios are what each GPU measured, with no
normalisation. Independent cross-family review remains open. The evidence below retains failed/incomplete history
and links each completed, separately scoped native follow-up.

## Evidence progress (2026-12-02)

- `results/20261202-yolov8s-nvidia/`: all five NVIDIA YOLOv8s throughput
  cells have three valid runs with 304 post-discard samples each, plus three
  separate direct TensorRT inference runs. This is the RTX 4060 Laptop reference;
  AMD results and matched-load p99 remain required. The fakesink throughput graph
  does not replace the required metadata/message-probe workload.
- `results/20261202-vpp-pipeline-diagnostic/`: short pipeline diagnostics after
  VA state reuse, and alternating three-run B8 synchronous/overlap comparison.
  All-source progress and teardown pass; these do not satisfy sustained parity.
- Existing incomplete/failed history is retained. Overall acceptance stays open
  pending AMD sustained runs, metadata/looping/resource checks, and matched-load
  source-to-metadata latency.

- `results/20261203-parser-scope/`: 32 validated short observations, including
  alternating B1/B4 before/after comparisons. Only YOLO11n B4 has disjoint run
  ranges (+37.5% median); other comparisons are inconclusive. Sustained gates
  remain separate.

- Direct merge now revalidates relocated raw logs and execution/resource/telemetry
  sidecars, recomputes rates and medians, and refuses short or failed warm-ups.
  The message-probe inference gate requires at least 300 audited seconds;
  historical summaries without raw execution records remain unmeasured.

- `results/20261203-msgprobe-sustained-r1/`: both runtimes completed all 30
  measured message-probe runs on the parser-scope baseline. All raw hash/CSV/clock
  audits pass, along with all five latency and AMD zero-copy gates. The 48 MB
  lossless archive retains 428 raw files (954 MB uncompressed), with every member
  reverified against its original digest and size. This predates #999/#1000;
  sustained direct inference and internal resource coverage remain pending.

- `results/20261203-staging-streams-b1/`: 24 audited short observations bind
  staging and stream-wait changes to disjoint B1 throughput ranges: 386.07 →
  410.07 → 480.47 FPS, with overlapping matched-load p99 ranges. Raw native
  red/green gates are retained. The final optimized sustained matrix is separate.
- `results/20261203-nvidia-direct-sustained/`: all five cells have three audited
  300-second direct runs and separate warm-ups. AMD public-provider measurements
  and final internal resource/short-loop checks remain pending.
- A separate opt-in public GstBuffer diagnostic preserves reference counts and
  pool reuse under CPU tests. It is not injected into frozen performance runs;
  native compatibility and overhead must be checked before interpreting profiles.
- Pool diagnostics now distinguish pooled/private stage observations and count
  public ELF acquisition outcomes and elapsed time. The capacity-two CPU fixture
  proves 200 successes, 100 exhausted nonblocking acquisitions and one inactive
  return without changing ownership or status. Full native profiles remain
  queued after the frozen pipeline and provider series.
- Successful HIP copy requests now report directional payload bytes, with
  pitched-row accounting and alias deduplication. CPU fixtures preserve output,
  failed-call status and allocations nested inside a copy. Graph-internal DMA
  remains outside this API observation scope; native coverage and overhead must
  be verified separately.
- `results/20261203-msgprobe-sustained-r2/`: the optimized runtime completes all
  30 pipeline runs and passes raw post-collection audit against the NVIDIA
  reference. Throughput is 98–132% of that reference; all five p99 and zero-copy
  gates pass. B1 improves 31.3% versus the prior AMD sustained series, while the
  larger cells are 2.4–8.6% lower. Provider-only and internal-resource acceptance
  remain separate and pending. The archive also preserves a rejected preflight
  argument and the resource queue's correct hold; a separate corrected retry is
  collecting the provider series.
- `results/20261203-amd-direct-sustained/`: all four supported public-provider
  cells pass three raw-audited 300-second runs and separate warm-ups. Medians
  are 679.41/1207.01/1444.46 FPS at B1/B4/B8, above the available laptop
  reference under the declared graph protocols. Same-shape AMD B16 remains
  unmeasured. All 31 resource/loop observations pass structural audit; N16 RSS
  growth is receiving a longer follow-up before a resource-bound conclusion.
- `results/20261203-n16-resource-extended/`: the 900-second follow-up passes raw
  audit and shows an RSS plateau after roughly 300 seconds, with a peak below
  the prior short profile, constant descriptors/imports/events/pinned capacity
  and balanced teardown. The separate alternating B8 comparison reproduces
  staging's throughput cost; #999 is active again while copy policy is tested.

- `results/20261203-sample-staging-b1b8/`: actual-sample readback recovers B8
  from 767.47 to 942.20 FPS (+22.8%) with disjoint ranges; B1 ranges overlap.
  All 24 short observations pass raw audit. Its B8 range overlaps pre-staging,
  so no further baseline improvement is established.
- `results/20261203-provider-observer-abi-fix/`: completion audit removes two
  test-only provider getters, preserving the model-I/O guard at the file
  boundary. CPU and the complete native archive match clean main's provider
  symbol set without header/golden edits; thirteen native checks pass. The
  preceding matrix is intentionally interrupted and preserved, not accepted.
  All 747 frozen include/seam files remain unchanged. A fresh serial pipeline,
  provider, resource/loop and extended N16 queue runs on final `90810df3`;
  acceptance of this latest build remains pending.

- Resource diagnostics now offer creation-only surface counters and attribute
  public pool acquisitions to the mux module, other modules, or unknown callers.
  The observer leaves opaque surface release callbacks untouched. Two local-DSO
  CPU fixtures preserve API returns, alias forwarding and external release
  callbacks; conservation and malformed-evidence cases pass. All 53 harness
  tests pass in the isolated public-library container (host: five dependency
  skips). Native compatibility, overhead and profiles of this diagnostic update
  remain pending; frozen runtime and sustained pipeline measurements are unchanged.

- The roadmap's actual-size versus padded partial-batch evaluation now has a
  separate diagnostic mode (`PARTIAL_POLICY_RESULT`) that cannot feed the formal
  same-shape inference gate. CPU shape/admission/release contracts and all 53
  harness tests pass. A model-pinned dynamic-batch plan rejects unsupported static
  shapes; native preflights and alternating B1/B2/B3/B4 actual-versus-capacity-four
  observations are queued after the complete frozen resource/audit chain. This
  does not alter runtime policy or promote an unmeasured optimization.

- The benchmark's batch-eight limit is now distinguished from public-provider
  capability. A separately queued B16 probe verifies actual output shape and
  every value against sixteen independent B1 references before any throughput
  run. Corrupted, non-finite and wrong-batch CPU cases fail as required; all 54
  harness tests pass. Native numerical/preflight/warm-up/three-run evidence
  remains pending. The pipeline's conservative capacity-four policy and the
  existing timed matrix remain unchanged; B4 rates never stand in for B16.

- Finite EOS stage receipts now count decoded-source, decoder, converter, mux,
  infer and sink frames independently, with per-source totals and batch-size
  histograms. All five NVIDIA cases re-audit successfully: 62 frames per source,
  including 992 frames at every N16 stage. All 56 harness tests pass. Matching
  AMD checks, including actual primary calls/samples versus expected chunks,
  are queued after the existing chains; these are correctness observations,
  not FPS evidence or private NVIDIA provider-call measurements.

- `results/20261203-tracker-component/`: twelve isolated CPU observations
  separate IOU wrapper preparation, `NvMOT_Process`, and output attachment plus
  temporary cleanup. With one source, twenty detections and 960×544 tracker
  dimensions, public output-mask capacity falls from 2,139,095,040 bytes/frame
  to zero. Median preparation is 504.825 ms before and 0.177 ms after; backend
  processing remains about 0.011 ms. Only the wrapper source differs, and the
  plain/observed total-time ranges overlap within each version. The complete
  57-test harness suite passes. These are local CPU component results; a separate
  AMD-host repeat is queued after all timed workloads. The frozen runtime and
  sustained matrix are unchanged.

- `results/20261203-output-component-harness/`: a standalone diagnostic now
  separates the existing output-staging helper, custom-parser bridge and
  metadata attachment. CPU contracts verify twenty distinct boxes/classes and
  reject failed, corrupt or non-finite parser results; a CPU build cannot claim
  device staging. All 58 harness tests pass. Three alternating native
  plain/observed pairs are queued after the other measurements, with device
  readback, fixed synthetic output contents and explicit measurement scopes.
  No production source, interface or frozen timed graph is changed; native
  device timings remain pending.

- `results/20261203-b16-supplement-auditor/`: the separate B16 post-auditor
  requires numerical correctness, exact output shape, complete warm-up and
  three 300-second raw executions. It binds source/library/model/build/control
  identity to the final core runtime while preserving the newer benchmark's
  separate provenance. Malformed, incomplete, changed, short and partial-batch
  evidence cannot expose a rate. All 60 harness tests pass; the read-only
  supplemental audit is queued after B16 export. Native support and rate are
  still unproven.

- `results/20261203-amd-direct-final-abi/`: final `90810df3` completes all
  twelve public-provider measurements plus four warm-ups. Raw and identity
  audits pass, with median B1/B4/B8/B4-tracker-labelled rates of
  679.95/1211.68/1447.61/1221.82 FPS. The four ratios against the available
  laptop reference are 1.119–1.948×; hardware-class and graph-protocol differences
  remain explicit. B16 is still separate and unmeasured in this core series.
  The premature local-copy audit is preserved as rejected; the completed-copy
  audit passes without restarting native runs. Resource collection now follows
  the successful provider worker.

- `results/20261203-observer-release-generation-fix/`: the first final-runtime
  900-second application completes cleanly, but two untracked releases correctly
  reject its API resource evidence. CPU tests reproduce HIP/VA handle reuse
  before an older release wrapper returns. The observer now preserves allocation
  generations and rolls back failed releases without suppressing genuine gaps.
  All 61 harness tests pass (host: seven dependency skips); native compatibility
  passes and only the rejected extended diagnostic is repeated. The 31 main
  resource observations pass independent raw audit. Rejected evidence stays
  immutable; finite-window resource bounds remain unassessed pending the repeat.

- `results/20261203-msgprobe-final-abi/`: final `90810df3` passes complete
  transported raw/identity audits: thirty pipeline measurements, twelve provider
  measurements, 31 main resource/loop observations and the corrected 900-second
  N16 follow-up. Pipeline medians are 474.03/860.09/943.94/858.31/795.75 FPS;
  all p99 and zero-copy thresholds pass against the available laptop reference.
  Extended RSS fluctuates around 1283–1331 MiB by 100-second medians, with constant
  descriptors/imports/events/pinned capacity and balanced teardown. B8 RSS growth
  over 300 seconds and the observed profile's 3.6% throughput difference remain
  explicit limitations. The verified lossless archive and standalone plots retain
  exact scopes; the declared-pair verdict, supplemental B16 and remaining correctness/component
  evidence are still separate. The original rejected extended run is preserved.

- `results/20261203-partial-policy-native/`: all eight preflights and 24
  alternating 30-second actual-size/padded-to-four observations pass native,
  transport and independent raw/identity audits. Useful-FPS median ratios are
  2.117/1.629/1.277/1.003 at actual sizes 1/2/3/4; only the first three have
  disjoint ranges. One context/program is active per process; simultaneous
  residency and production admission/budgeting remain unproven. No production
  policy, core rate or formal inference gate is changed. Six temporary-copy
  corruptions are rejected with the accepted originals unchanged.

- `results/20261203-b16-provider-native/`: full B16 output shape and all
  11,289,600 values match sixteen independent B1 references with zero numerical
  error. Preflight, warm-up and three 300-second runs pass complete transport
  and maintained supplemental raw/identity audit. Median is 1490.70 FPS, range
  1484.14–1491.09, or 2.075× the available 718.45-FPS laptop reference. The
  newer benchmark binary is explicit; core data and production capacity-four
  chunks remain unchanged. Same-class acceptance remains unmeasured. Finite
  AMD conservation and native component repeats follow serially.

- `results/20261203-finite-amd-final-abi/`: all five finite AMD graphs
  conserve 62 frames/source through source/decode/convert/mux/infer/sink and EOS,
  including 992 N16 frames. Successful primary call counts 62/63/65/63/257 match
  actual batch/chunk boundaries. The matching NVIDIA stage counts pass too;
  its private provider calls remain unmeasured. No FPS is inferred from EOS data.
- `results/20261203-tracker-component-native/`: twelve native CPU repeats
  confirm wrapper preparation 84.9836→0.0338 ms/frame and mask capacity
  2,139,095,040→0 bytes/frame. Only wrapper source differs; backend remains
  microseconds. Plain/observed total ranges overlap. Full raw/source/sum audit
  passes; this is a component correction, not an end-to-end speedup claim.
- `results/20261203-output-component-native/`: six device output-component
  repeats pass full raw/source/parser identity and timing-sum audit. Per-sample
  medians are 0.655736 ms staging, 0.449611 ms parsing and 0.002777 ms attachment;
  observed/plain totals overlap. Synthetic `[1,84,8400]` data and twenty checked
  boxes keep scope explicit: no provider/model inference or pipeline FPS.

- `results/20261203-b8-resource-extended/`: the targeted 900-second B8 repeat
  passes native, transport, compatibility and independent raw/core-identity
  audit. RSS approaches 1161 MiB; the final five 100-second medians differ by
  about 0.54 MiB, and the 1167.15-MiB peak stays below the prior short profile.
  Descriptors/imports/events/pinned capacity remain constant and all ownership
  retires. This addresses the observed 300-second rise within the tested window;
  it does not claim an all-duration bound or causal memory/FPS improvement.
