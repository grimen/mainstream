# Sustained DeepStream parity harness

Run the CPU acceptance tests with:

```sh
python3 -m unittest discover -s tests/perf/ds_parity -v
```

The same tests are registered with CTest one by one (`ctest -L ds_parity`), so
`just test` and `just gates` run them. A test that needs a missing compiler or
development header reports as skipped there, not as passed.

The run root contains `assets/` with the pinned ONNX, COCO labels, custom parser,
and `sample_1080p_h264_x8.mp4`. Generate platform-specific absolute paths before
running. NVIDIA paths refer to the `/benchmark` container mount.

```sh
python3 tests/perf/ds_parity/generate_configs.py nvidia RUN_ROOT --path-root /benchmark
python3 tests/perf/ds_parity/generate_configs.py amd RUN_ROOT
python3 tests/perf/ds_parity/run_benchmark.py --runtime nvidia --root RUN_ROOT
python3 tests/perf/ds_parity/run_benchmark.py --runtime amd --root RUN_ROOT \
  --repo REPO --app BUILD/apps/mainstream-app/deepstream-app
```

Every cell gets a separate warm-up and three measured processes. `--seconds 300`
requires at least 300 one-second PERF rows after discarding ten rows. Launchers
allow fifteen additional seconds for startup and the discarded interval. A slow
engine build can still invalidate a run; compile engines before measuring. Do
not replace missing samples with wall-clock process duration. Use a fresh root
for retries, retaining the original failure evidence.

Build the AMD application and plugins with `-DCMAKE_BUILD_TYPE=Release` for
throughput comparisons. The manifest records the CMake build type, compiler
paths, optimization flags, and cache digest alongside binary hashes. Earlier
YOLO11n pipeline measurements used Debug (`-g`, no optimization); retain them
as diagnostic history, and measure Release separately before attributing the
pipeline gap to GPU capacity.

Record direct backend and provider measurements separately:

```sh
python3 tests/perf/ds_parity/direct_metrics.py --runtime amd --root RUN_ROOT \
  --provider-repo REPO --provider-build BUILD
python3 tests/perf/ds_parity/direct_metrics.py --runtime nvidia --root RUN_ROOT
python3 tests/perf/ds_parity/direct_metrics.py --merge --amd-root AMD_ROOT \
  --nvidia-root NVIDIA_ROOT --output direct.json
python3 tests/perf/ds_parity/compare_results.py --amd-root AMD_ROOT \
  --nvidia-root NVIDIA_ROOT --direct-metrics direct.json --output acceptance.json
```

`infer_fps` on AMD requires public `provider_run` measurements; backend-only
rates never fill that gate. TensorRT queries are converted to images/second
using the explicit input batch. MIGraphX reports images/second when passed
`--batch`. Its compiled device caches use the provider's recorded v3 format;
the app's `model.mxr` is an ONNX marker, not a compiled program. A later
environment refresh never supplies historical per-run engine hashes.

### Verdicts and exit status

`compare_results.py` and `compare_e2e.py` report one `acceptance` state:

- `incomplete`: an evidence error, or at least one unmeasured gate.
- `targets_not_met`: evidence is valid and a measured gate failed.
- `reference_engine_unbound`: every gate passed, but the NVIDIA engine is not
  bound to the pinned ONNX (see "TensorRT engine binding").
- `reference_pair_undeclared`: every gate passed, but no AMD/NVIDIA reference
  pair was declared, or the declared pair is not what the two series recorded.
- `parity`: all of the above hold.

The hardware line and the legacy series name come from the `rocminfo` and
`nvidia-smi` probes each series recorded; a series without them is named
`unrecorded`. Parity is measured on a declared reference pair, not on
equivalent hardware: the two GPUs need not be the same class, and no
normalisation is applied, so the ratios are what each GPU measured. Pass
`--reference-pair AMD_GPU NVIDIA_GPU`; it holds only when those are the GPUs
both series recorded. Every verdict is reported with that pair
(`acceptance_hardware`), so a `parity` result always names its hardware. `compare_e2e.py --resource-audit PROOF` takes the output
of `resource_audit.py`; without it the resource gate is `unmeasured`.

Both tools exit non-zero for `incomplete` and `targets_not_met`, and zero for
`parity` and the two `reference_` states.

On the fakesink path `run_benchmark.py` records the digest of each warm-up log
(`run0.log`) and `compare_results.py` re-hashes and re-parses it like a measured
run, so an FP32 fallback or pipeline error during a warm-up that still exits
zero is an error. The two fakesink sets committed before that
(`20261202-yolo11n`, `20261202-yolov8s-nvidia`) have no recorded warm-up digest
and report `log_hash_unrecorded`.

Metadata preflight uses `preflight.txt`, enabling KITTI output at B1. After that
separate run, use `metadata_check.py --runtime RUNTIME --root RUN_ROOT`. The
checker validates the canonical sixteen-field record, finite boxes and
confidence. This is a B1 preflight, not a proof of all-cell metadata correctness.
Short-file looping and resource boundedness also need separate evidence.
AMD launchers additionally save `runN-resources.jsonl` samples scoped to the
launched process: RSS/VSZ, pin/lock counts, threads, FDs, and per-client DRM
fields with their original units. Duplicated DRM client IDs are counted once.
Unavailable fields remain missing or null; these samples do not imply that
the kernel exposes every HIP allocation or that boundedness has passed.

Keep YOLOv8s in a separate run root and pass `--model yolov8s.onnx` to config
generation and the runner. Do not mix it with the YOLO11n baseline.

## Recovered YOLO11n baseline, 2026-12-02

`results/20261202-yolo11n/acceptance.json` is generated from the original AMD
RX 7900 XT and NVIDIA RTX 4060 Laptop GPU matrices. `raw-evidence.tar.gz` retains
the corresponding commands, configs, manifests, raw logs, and telemetry. This
is a desktop-versus-laptop baseline, not a same-class hardware result or the
frozen YOLOv8s reference pipeline.

Acceptance is **incomplete**. AMD B4 and B4+IOU stop progressing; B4 run 3 fails
inference drain; B8 run 3 starves source 5. NVIDIA N16 spends about 231 seconds
rebuilding its engine in each measured process and misses the stable window.
Compiled AMD cache hashes were not recorded at measurement time. Provider FPS,
pipeline p99, complete metadata/looping validation, and boundedness remain
separate requirements. Successful process exit does not override starvation.

The subsequent [Release diagnostic](results/20261202-release-diagnostic/REPORT.md)
records three valid short runs each for B1, B4, B8, and B4+IOU on the rebased
stack. It retains its own manifests and raw evidence and does not fill the
sustained acceptance gates.

## Frontend stage diagnostics

`stage_bench.c` runs a supplied GStreamer graph and counts buffers at
`identity name=measure`, prints negotiated caps, and reports actual elapsed
sample intervals. Arguments are measured seconds, discarded seconds, loop
seek enabled (`0`/`1`), and the graph. Early EOS and empty stable intervals
produce incomplete measurements. Compile with the native compiler and
`pkg-config --cflags --libs gstreamer-1.0`.

For AMD, compare a graph ending in `nvv4l2decoder va-memory=true ! identity
name=measure ! fakesink sync=false` with the same graph inserting
`nvvideoconvert nvbuf-memory-type=2 ! video/x-raw(memory:NVMM),format=NV12`
before the probe. Use the Release plugins and pinned clip. These single-source
graphs count decoded frames; a mux buffer count is a batch count. Stage results
are ablations, and do not fill pipeline acceptance or latency gates.

The [VA processing-state comparison](results/20261202-va-vpp-reuse/REPORT.md)
retains three matching before/after conversion runs, their source/plugin
digests, and raw evidence. Its stage gain remains separate from pipeline and
sustained acceptance.

## Message-probe series and source-to-metadata latency

`e2e_bench.c` runs the frozen YOLOv8s pipeline with real `nvmsgconv` payloads
consumed at the final probe. Compile against public headers and GStreamer:

```sh
cc -std=c11 -O2 -Wall -Wextra -Werror -I "$REPO/includes" \
  e2e_bench.c $(pkg-config --cflags --libs gstreamer-1.0 gstreamer-video-1.0) \
  -ldl -lm -o "$ROOT/bin/e2e_bench"
```

The NVIDIA reference uses the same source with SDK public headers inside the
recorded DeepStream container. It uses public metadata APIs, without linking
closed implementation libraries into MainStream. Generate PGIE configs with
`generate_configs.py`. Supply an identical `assets/msgconv.ini` on both hosts,
with enabled sensor/place/analytics entries for source IDs 0–15. Record that
file's digest with the model, labels, parser and video assets.

`run_e2e.py --runtime amd --root "$ROOT" --binary "$ROOT/bin/e2e_bench"
--repo "$REPO" --app "$APP"` defaults to all five cells, three measured runs,
300 seconds, a separate 30-second warm-up, and ten discarded seconds per
process. NVIDIA uses `--runtime nvidia` and the same root/binary arguments;
its container runs the benchmark as the caller's UID and pins the local image
ID. Set the AMD plugin, HIP, graph, overlap and cache environment explicitly.
Use a fresh root; an existing manifest is never overwritten.

The throughput mode uses looping URI sources and records emissions over a full
monotonic window. Its latency is null. The latency mode paces compressed input
at 30 FPS per source before decoding, records exact `(source, PTS)` identities,
and drains every offered frame, including completions after the window ends.
Use the pinned 384.8-second long clip so all 310 seconds fit before file EOS.
Its nearest-rank p50/p99 include every completed measured cohort member; CSV
percentiles and counts are independently recomputed by the controller. The
separate short-file loop test remains required.

Per-run JSON binds command, model/config/message-config/binary/cache digests,
raw log/CSV/resource/telemetry hashes, clock bounds and graph counters. The
controller requires all-source progress, valid metadata/payloads, a full clock
window and successful warm-up. Resource samples retain RSS/VSZ, pin/lock,
FD/thread and DRM client fields. Summary spreads do not establish that every
internal import/event/buffer count is bounded; unavailable counters remain
unmeasured. Keep this message-probe series separate from prior fakesink runs.

## API resource observer (separate diagnostic)

`resource_observer.c` is a test-only Linux preload library. It observes successful
public HIP allocation/free, event/stream, graph/exec, external-import/mapping and
host-registration calls, plus NvBufSurface and VA surface/config/context/buffer
lifetimes. It intercepts direct bindings and explicit `dlsym` lookups. Same-kind
API aliases count once; VA IDs are scoped by display. A fixed 65,536-slot registry
and one-second sampler bound the observer's own storage and output.
`NvBufSurfaceDestroy` releases through the surface's own owner callback, so a
destroy the observer cannot place (an imported surface, or the last of several
references, released by a GLib free callback) is forwarded to any loaded
definition instead of stopping the diagnostic.

```sh
cc -std=c11 -O2 -Wall -Wextra -Werror -shared -fPIC resource_observer.c \
  -ldl -pthread -o resource_observer.so
LD_PRELOAD=/absolute/path/resource_observer.so \
MAINSTREAM_PERF_RESOURCES=/absolute/path/api-resources.jsonl COMMAND
```

Use this only for a separately identified AMD resource/overhead diagnostic.
Record the library/source digest and compare instrumented and uninstrumented
runs before interpreting its impact. Do not change an in-flight series. HIP
allocation/registration units are bytes, external mappings and execution objects
are handles, NvBufSurface units are requested frame capacity, and VA buffers
report requested bytes. These API counts supplement process/DRM telemetry;
they do not enumerate hidden driver allocations or guarantee interception of
locally bound calls. One-second `glibc_heap` samples use public `mallinfo2()` to
report arena, in-use, free and mmap bytes separately from RSS. Allocator caches
can remain classified as in-use; these fields do not by themselves establish
live ownership or a leak. Nonzero registry overflow or untracked releases makes
coverage incomplete. Missing counters must not be interpreted as measured zero.

The CPU fixture checks real dynamic and direct bindings, aliases, equal VA IDs
on different displays, failure return preservation, live samples, balanced
teardown, unknown releases and registry exhaustion without any GPU dependency.

Resource lookups retain their original implementation across multiple modules.
Opaque release callbacks outside a local module's dependency scope use the
recorded allocation origin when the caller's implementation cannot be resolved.
An unresolved call stops the diagnostic immediately; its evidence is invalid.
Some MainStream plugins contain locally bound surface API copies, so the full
observer cannot safely cover every opaque surface callback. Compile with
`-DMAINSTREAM_PERF_NO_SURFACE=1` for a separate HIP/VA diagnostic. Its
`surface_observation: false` explicitly leaves surface counts unmeasured; zero
surface counters in that mode are not a measured zero. Validate compatibility
and overhead before interpreting any native profile.
Direct calls from a local plugin resolve in that caller's dependency scope.
`binding_overflows` or `resolution_failures` also make observer coverage
incomplete; locally bound calls that bypass interposition remain unmeasured.

Use one `%p` marker in `MAINSTREAM_PERF_RESOURCES` (for example,
`run.api.%p.jsonl`) when a measured program can exec helpers. The observer expands
it to each process's PID and records `pid` in every snapshot; its output FD is
closed across exec. Validate the measured PID's file against the controller's
execution record. Helper files remain separate evidence. A literal shared path
does not provide this separation.

The observer also aggregates successful public `hipMemcpy`, `hipMemcpyAsync`,
`hipMemcpy2D` and `hipMemcpy2DAsync` requests. Payload bytes follow the public
[HIP copy-kind definitions](https://github.com/ROCm/HIP/blob/rocm-7.2.3/include/hip/driver_types.h#L363):
host/device directions remain separate, including default or unknown kinds;
the NoCU device-copy variant counts as D2D. Pitched copies count width × height,
excluding row padding. Nested aliases count once, while nested allocations
remain observable. Failed calls retain their original status and add no bytes.
These are API-accepted payloads, not measured DMA traffic or completion times.
Graph replay does not repeat host API calls, so copies inside replayed graphs
are outside these counters. Preserve that scope when reporting results.

For a separate public buffer-lifetime diagnostic, compile `e2e_bench.c` with
`-DPARITY_BUFFER_DIAGNOSTIC=1` and append `--resource-diagnostic` to its normal
arguments. That build refuses ordinary benchmark invocations. It emits one-second
`BUFFER_STATS` snapshots and a final snapshot after pipeline destruction. A
miniobject qdata destructor counts releases without taking a buffer reference;
source, mux, inference, and sink observations share one registration per object.
Pool reuse increments observations without inventing new objects. Live counts
include pooled objects and therefore do not measure checked-out pool occupancy.
The diagnostic session must outlive its observed buffers.

Each stage also distinguishes observations backed by a buffer pool from private
buffers using the public `GstBuffer.pool` field. The mux stage therefore exposes
private output fallback usage without changing the pool or holding extra refs.
It does not identify why an output used a private buffer.

Compile the API observer with `-DMAINSTREAM_PERF_GST_POOL=1` and GStreamer
`pkg-config` flags to aggregate public ELF pool-acquisition calls, successful
returns, exhausted nonblocking acquisitions, flushing/other returns and elapsed
time. Results are forwarded unchanged. These process-wide API counters are
separate from mux-output membership observations; explicit `dlsym` acquisitions
that bypass ELF interposition remain outside this scope. Disabled builds emit
`gst_pool_observation: false`. The CPU test uses the documented
[bounded pool acquisition contract](https://gstreamer.freedesktop.org/documentation/gstreamer/gstbufferpool.html):
two held buffers exhaust a capacity-two pool, and inactive acquisition returns
flushing. Native coverage and overhead still require separate validation.

`test_buffer_stats.py` checks borrowed references, a real bounded GStreamer pool,
and concurrent stage observations using CPU-only public APIs. Native compatibility,
overhead, and sustained resource profiles are separate checks. Keep diagnostic
results separate from the uninstrumented parity matrix.

## Sustained direct inference

After releasing the GPU from pipeline work, use `direct_metrics.py --runtime
nvidia --root "$ROOT" --seconds 300 --warmup-seconds 30`. The reference retains
its explicit batch shape, disabled data transfers and default disabled CUDA
Graph protocol. Acceptance parses the tool's successful completion and actual
host measurement window, rather than counting engine load as measured time.

For AMD, pass `--provider-repo "$REPO" --provider-build "$BUILD" --provider-seconds
300 --provider-warmup-seconds 30`. The wrapper benchmark admits graph capture
only during its ten startup calls, seals before the timed window, and checks
that every output remains on device. Set graph and timing controls explicitly;
a requested graph run without verified replay counters remains unmeasured.
Ordinary mode is independently supported. Warm-up output/release failures abort
without a rate. Backend-driver rates remain separately labeled diagnostics.

`observed.py` captures each direct command's actual PID, one-second resources
and GPU telemetry, deadlines, artifact digests, exit status and file hashes.
Its execution record accompanies the raw log. Container PIDs refer to the
container's own `/proc` namespace. Provider measurements use the actual elapsed
window and completed call count; the TensorRT parser converts queries to frames
using the verified batch. MIGraphX's driver `Rate` already includes its batch
factor ([ROCm 7.2.3 `perf_report`](https://github.com/ROCm/AMDMIGraphX/blob/rocm-7.2.3/src/program.cpp#L977)); it is not multiplied again.
Existing direct result files are never overwritten.

Direct merge revalidates the raw logs, execution records, PID resource samples
and telemetry digests. It recomputes rates and the three-run median, requires a
successful separate warm-up and a full sustained window, and checks consistent
engine/wrapper identity. `--audit-seconds` defaults to 300; shorter diagnostic
merges cannot supply the message-probe sustained inference gate. Keep the
`.execution.json`, `.resources.jsonl` and `.telemetry.jsonl` sidecars when relocating
evidence. Merging historical summaries without those raw files leaves the rate
unmeasured. The audit does not change the recorded benchmark package.

### TensorRT engine binding

A serialized engine does not carry its source model, and neither `trtexec
--loadEngine` nor nvinfer's `model-engine-file` consults the ONNX. Build every
NVIDIA cell's engine with `nvidia_engine.sh RUN_ROOT CELL MODEL` before
measuring. It writes `nvidia/CELL/engine-build.log` and `engine-build.json`,
which records the digests of the ONNX, the engine and the build log. The
NVIDIA runners (`run_benchmark.py`, `run_e2e.py`, `direct_metrics.py`) refuse
to start without a matching record and store its digest in their manifest.

The auditors classify each cell as `bound`, `unbound` or `mismatch`. A
mismatch (other model bytes, another engine, a build log naming another model,
a changed record) is always an error. Unbound evidence is an error by default.
`--allow-unbound-engine` on `direct_metrics.py --merge`, `compare_e2e.py` and
`compare_results.py` audits it anyway, reports `nvidia_engine_binding:
unbound`, and never reports `parity`. This binding is an attestation made by
the harness at build time; it cannot prove what an engine contains.

Every NVIDIA result set committed before this record existed is unbound:
`20261202-yolo11n` (and its follow-up), `20261202-yolov8s-nvidia`,
`20261203-msgprobe-sustained-r1` and `20261203-nvidia-direct-sustained`, and so
is every comparison that uses them as its reference
(`20261203-msgprobe-sustained-r2`, `20261203-msgprobe-final-abi`,
`20261203-amd-direct-sustained`, `20261203-amd-direct-final-abi`,
`20261203-b16-provider-native`). `20261202-yolov8s-nvidia` keeps build logs that
name `yolov8s.onnx`, but without digests.

Pipeline revalidation also binds every saved PGIE config and performance control
to its run. Requested graph mode must have successful replay counters in the raw
log, consistent with the recorded counters; a summary cannot replace that proof.
New manifests also record SDMA, peer-SDMA and host-coherency environment controls.
An explicit copy-control selection must match between pipeline and direct
evidence; historical omissions cannot supply an explicit matching selection.

After collecting the separate resource protocol, run `python3 resource_audit.py
--root "$RESOURCE_ROOT" --output resource-audit.json`. The audit requires all five
compatibility and sustained profiles, three observations per overhead mode for
B1/B8, and the three short-loop cells. It rechecks raw file digests, execution
records, RESULT/CSV agreement, PID and clock coverage, graph replay, ownership
conservation, pool outcomes and final release. Helper processes cannot supply
the measured process's API samples. Overhead medians are recomputed from runs.

An audit with `valid: true` establishes complete, consistent observations. Its
`bounds_verdict` remains `unassessed`: finite sample counts and clean teardown
alone do not establish bounded steady-state resources. Inspect the reported
ranges and first/last quintile medians alongside process RSS, allocator usage,
DRM memory, visible buffer lifetimes and allocation/import/event counts. Public
GstBuffer observations include idle pooled objects; API copy payloads omit graph
internal traffic. Disabled surface-object observation remains unmeasured.
