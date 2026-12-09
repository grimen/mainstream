# CPU interface regression gate against NVIDIA DeepStream

Packet #1010 implements CPU-first comparisons against **NVIDIA DeepStream 9.1**.
The reference is never another MainStream build. At 5% or greater average latency
slowdown, an interface warns; at 10% or greater, it fails. Thresholds apply to each
interface independently; faster APIs cannot offset a slower API.

This suite is still under construction. The inventory currently tracks 282 CPU
entry points, 24 device entry points, and 10 internal provider symbols. Missing
CPU workloads prevent a complete result. C++ methods, plugin properties, network
services, and language bindings need further inventory expansion. This document
and a green unit-test result do not establish whole-SDK performance parity.

## Run

Use the already installed reference image; the runner never pulls an image:

```sh
python3 tests/perf/interface_regression/run.py --output /absolute/fresh/evidence
```

The default image is `nvcr.io/nvidia/deepstream:9.1-triton-multiarch`. Its full
local image ID is pinned before compilation. `--image` selects a different local
image and `--cpu` selects one CPU from the process's allowed affinity.

NVIDIA reference execution is a black-box reference run as allowed by AGENTS.md
rule 6 (NVIDIA reference runs). Inside the NVIDIA container only, the harness
compiles throw-away test clients from our public-header sources, links them
against the DeepStream libraries installed in the image, loads those libraries
and runs the documented API calls to measure latency. It hashes the vendor files
to identify them. Nothing is derived from the binaries: no disassembly, no
symbol or export tables, no ABI probing, and no behaviour adopted because
NVIDIA's binary does it. Nothing closed is linked into any MainStream library or
deliverable. Only measurements and their evidence are committed; the evidence
must not contain vendor libraries.

Each reference client is compiled once and copied byte-for-byte to the candidate
location. Both variants run in the same pinned image with identical clients,
public headers, system runtime dependencies, CPU affinity, and environment
(except the library search path, below). The candidate
libraries are compiled from the checked-out MainStream sources without tracing.
Runs use `--runtime=nvidia --gpus all --network=none` to supply the real NVIDIA
driver required to load NVIDIA's surface library. The link-time CUDA stub is
never a runtime baseline. GPU identity and driver version are recorded. Workloads
time host metadata and `NVBUF_MEM_SYSTEM` operations. They do not run inference or
image kernels. The NvDCF query fixture may initialize a device-owned context
outside timing, as described below. GPU mapping/cache-sync APIs are separately
classified from these host-memory workloads.
The NVIDIA libraries retain their vendor build; their internal compiler flags are
not available. The client records the library actually supplying its public entry point, so accidentally resolving both variants to NVIDIA cannot pass.

Candidate processes are isolated from NVIDIA code, including setup and teardown
helpers. Their library search path holds only the MainStream build; the NVIDIA
and CUDA directories are on the reference path alone. The shared clients also
name NVIDIA's `libnvds_utils` and the CUDA driver; on the candidate side empty
placeholder libraries satisfy those names, so every symbol comes from
MainStream. Each candidate client lists every shared object loaded into its
process, and the collector and the auditor reject a candidate observation that
loaded a library from the NVIDIA or CUDA install roots or with an NVIDIA library
name outside the MainStream build directory. Libraries unloaded before the
client reports are not listed.

For each interface, three process-level warm-up pairs precede eleven measured
pairs. Reference/candidate order alternates. Each measured process performs a
batch of 256 calls with fixtures prepared before the timed window and assertions
after it. The reported mean is total elapsed nanoseconds divided by total calls.
The measured client window includes loop/dispatch overhead. It is not a GPU
completion time or an estimate of every possible input distribution.

Session, logger and IOU lifecycle calls change process-global state, so their
clients run serially: fixture setup, then one call between its own pair of
clock reads. A clock pair costs about as much as these calls, and that constant
would be added to both sides and shrink the measured slowdown. Clients built on
`bench_driver.h` therefore calibrate one empty clock pair in the same process
(the minimum of 4096 back-to-back pairs) and subtract it once per clock pair
used: once per call in serial mode, once per window in batch mode. Each
observation records `raw_elapsed_ns`, `timer_pairs` and `timer_overhead_ns`
next to the corrected `elapsed_ns`, and the auditor rejects an observation
whose correction does not add up. The minimum never over-corrects, so a small
remaining bias leans towards hiding, not inventing, a regression; a window not
above the calibrated overhead fails the run. Both sides use the same client
binary, so both are corrected the same way. Batching serial calls into one
window was not possible, because each call needs a fresh global state.

Metadata acquisition cases recycle a spare entry through the public add/remove
lifecycle before timing, matching sustained pool reuse. Earlier exploratory
cohorts exercised first-use pool growth; those timings remain diagnostics for
that distinct profile and are not mixed with this one.

The fixtures represent small active CPU workloads: a video frame with object,
classifier, label, display and custom user metadata; isolated and clustered
DBScan boxes; typed YAML configuration parsing; GStreamer metadata bridges;
message/event/query and reload-event control traffic; enabled latency metadata
operations; metadata-only IOU tracking; and transform session controls without
launching image transforms. The NvDCF
capability query uses one shared live context initialized outside timing;
reference context setup may allocate device resources, while the timed method
only returns host-side capability metadata. Device tracking/encoding workloads
remain a separate coverage gap. SEI metadata add/get calls follow the C++ linkage
in the SDK header; their ABI symbol names are derived from our own compiled
public-header object. C-only alternatives do not satisfy that C++ interface.
The YAML parser uses a CPU GObject property sink with the expected public factory
identity rather than starting a GPU plugin. Its output digest is reported next
to the timing and never decides the result: a difference from NVIDIA's output is
an observed difference, not an expected value (AGENTS.md rule 6). Any parser
change must be justified from the public headers and documentation.
Logger output is sent to and checked
on a private Unix datagram receiver in the container's `/dev/log`; no host log
service is contacted. Logging validation and receiver reads are outside timing.

## Evidence and decisions

The output contains the image identity, compiler/build log, source/header closure,
client and library hashes, host identity, CPU controls, raw per-process logs,
per-variant JSON, and `REPORT.json`. `build.log` is the shell trace of
`build_container.sh`: toolchain versions and every compile and link command The comparator independently verifies the
parsed observations, log hashes, operation counts and recomputed averages.
Modified summaries cannot override the raw measurements. Acceptance also checks
the recorded source snapshot against the current tree; old runs cannot approve
changed implementations or benchmark code. Output digests, where provided by a
fixture, are reported per interface as `output_difference` (`same`, `differs`,
`varies between repetitions` or `not compared`) and listed in
`output_differences`. They never decide pass, warn or fail: NVIDIA's output is
not a correctness oracle. Correctness comes from each client's own assertions,
which are derived from the public headers and documentation, so a structurally
wrong candidate fails on its own.
Metadata copy clients check the deep-copy contract of `nvdsmeta.h` (distinct
child records with equal contents, user metadata copied through `copy_func`).
Surface clients fill position-dependent bytes, so a copy with the wrong pitch,
offset or plane fails, and check the created surface description. SEI clients
check the registered meta type and info through GStreamer's own meta lookup.

- `pass`: less than 5% slower for this validated interface workload.
- `warn`: at least 5% and less than 10% slower; process exit remains zero.
- `fail`: at least 10% slower, or a candidate correctness/API error; exit 1.
- `incomplete`: absent workload, invalid reference fixture, or insufficient
  observations with no stronger failure; exit 2.

A failed reference invocation has no usable timing baseline. A failed candidate
postcondition is an error, never a fast result. Missing coverage remains visible
when other interfaces fail. No threshold is relaxed in response to noise.

The decision is a point estimate on the mean of eleven processes; the CPU is
pinned but frequency governor, turbo and SMT are only recorded, not controlled.
An interface is `noisy` when either side's coefficient of variation across
repetitions exceeds 5%. Noise does not change the decision, but it is shown
with it: every noisy decision is printed with the word `noisy`, the report
lists them in `noisy_decisions`, and the gate prints how many decisions were
noisy. Read a noisy `warn` or `fail` as a candidate for a repeated run, not as
a settled regression; a noisy `pass` can equally hide one. A timing regression
alone does not prove semantic breakage.

To regenerate and verify the inventory and gate contracts locally:

```sh
python3 tests/perf/interface_regression/inventory.py tests/perf/interface_regression/inventory.json
python3 -m unittest discover -s tests/perf/interface_regression -p 'test_*.py'
cmake -S tests/perf/interface_regression -B build/interface-perf -DCMAKE_BUILD_TYPE=Release
cmake --build build/interface-perf
ctest --test-dir build/interface-perf --output-on-failure
```

The main build (`cmake -S src`) registers the same contract tests as the CTest
case `interface_contracts`; that case needs no docker, NVIDIA image or GPU.
These checks validate the harness. A full reference/candidate run is separately
required to produce a performance report. An incomplete report must not be used
as approval for the entire interface surface.

## Current correctness findings

These findings come from the clients' header-derived assertions, not from
NVIDIA's behaviour. The public metadata-copy fixtures check the deep-copy
contract of `nvdsmeta.h` (distinct copied children with equal contents), not just
scalar fields. MainStream currently fails `nvds_copy_classifier_meta` and
`nvds_copy_obj_meta` for missing copied child metadata. The audio GStreamer
bridge cannot construct a valid MainStream audio batch because the required
public audio metadata factories are absent. IOU tracking returns populated object
lists with `valid` left false; `nvdstracker.h` documents `valid` as true for a
valid batch entry. SEI metadata add/get C++ linkage declared by the public header is
absent from the tested native implementation. These are runtime findings outside
this packet's ownership.

Observed differences from NVIDIA's output (for example the YAML parser digests)
are reported only. They are not requirements and must not be resolved by
copying NVIDIA's behaviour.

Which interfaces are required comes only from the public headers and `abi/*.sym`
(`inventory.py`). The harness does not probe export tables of any library: an
interface without a measured pair is `unmeasured`, so the result is incomplete,
whatever either library exports. A reference client that fails to build or link
against a public-header symbol is a black-box result of using a documented API
and leaves the comparison incomplete; it is never turned into a candidate
requirement. Native reload events are included from their separate REST
component; no HTTP server is started.

No timing evidence is committed yet. The first recorded run (R5) was removed
before merge: it predated the timer correction, the candidate isolation check
and this rule, and its samples included a map of NVIDIA library exports, which
the clean-room rule forbids committing. A fresh paired run on the NVIDIA host
is pending.

The caller fixture sets the public `max_frames_in_batch` field explicitly before
exercising copy operations, so no fixture depends on how a factory initializes
that field. Observed reference failures in the ROI user-removal, latency-measurement, and host-surface
preconditions are tracked in [#1011](https://github.com/grimen/mainstream/issues/1011).
They do not receive invented timings or passing gates. The first exploratory run
predates these fixture corrections and is rejected as acceptance evidence.
