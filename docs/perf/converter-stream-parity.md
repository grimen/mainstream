# Converter synchronization and provider/pipeline throughput

Packet #1004 consumes #1003's explicit HIP YOLO decoder. Measurements use the RX
7900 XT, YOLOv8s FP16, and effective inference batch eight. Short observations
below are diagnostics, not three-run sustained acceptance results.

The converter previously made two device-wide waits per imported frame: generic
input coherence and completion of its own conversion kernel. These waits can
serialize conversion with inference. A private VA import already completes both
the producer surface and its cached linear copy. Its new current-call readiness
flag permits that specific, retained borrow to avoid redundant generic coherence.
Other inputs retain their original coherence operation. Conversion kernels now
use a reused nonblocking stream owned by their scratch object, and completion
waits on that stream. The synchronous API still publishes only completed pixels.

The input readiness flag is cleared on every call, including errors and cache
hits. Cache serialization and the original buffer reference remain held through
the reader's completion. Failed producer sync, private-copy completion, stream
allocation or owned completion cannot publish an apparently successful result.
Owned streams are retired before scratch storage is released.

Generic input coherence is now checked in every mode. A device-surface
conversion whose input synchronization fails is rejected, where the result of
that synchronization was previously ignored. The frame entry then falls back to
VPP or the host path as for any other HIP refusal. The element's device path
has no fallback and returns a flow error, which stops the pipeline.

Native tests cover unrelated nonblocking and legacy-default-stream work, owned
completion before independent readback, failure and retry, stream reuse/teardown,
and 24 changing VA frames with recycled cache entries. Existing GPU format,
crop and flip tests pass. The CPU converter test also passes in the local Nix
environment. Broader CPU inference compilation exposes pre-existing no-HIP
unused declarations in the consumed #1003 implementation; this packet does not
edit that ownership tree or claim the whole repository gate is green.

## Controlled observations

All modes run the full decode, conversion, mux, inference, metadata and message
graph in the same binary. Controls are recorded per observation:

| Mode | Scoped completion | Proven VA readiness | Private stream |
|---|---:|---:|---:|
| device | off | off | off |
| stream | on | off | off |
| ready | on | on | off |
| private | on | on | on |

Each column is one environment variable. The value `0` turns the behaviour off;
unset or any other value leaves it on, so the default is private mode.

| Column | Variable | Read |
|---|---|---|
| Scoped completion | `MAINSTREAM_CONVERT_STREAM_WAIT` | once, when a conversion scratch is created |
| Proven VA readiness | `MAINSTREAM_CONVERT_VA_READY` | once, when the element is created |
| Private stream | `MAINSTREAM_CONVERT_PRIVATE_STREAM` | once, when a conversion scratch is created |

They are diagnostic controls for matched comparisons in one build. Set them
before the process starts; a change afterwards does not affect existing
elements.

`MAINSTREAM_CONVERT_VA_TARGET` (read once, when the element is created) is a
separate control for same-size NV12 VA input to an NV12 device output with no
crop or flip. By default the VA video processor writes a VA-allocated,
DMABUF-backed device output directly, so the private linear copy and the HIP
copy from it are not needed. The output bytes are the same as on the copy path,
which `0` keeps. Readiness and stream modes above then apply only to inputs
that take the copy path.

One ten-second B8 observation after five discarded seconds measures 977.6 FPS
for device mode, 980.8 for stream, 1160.8 for ready, and 1166.4 for private.
Every full-graph validator passes. This shows why narrowing only the final wait
is insufficient: redundant input synchronization remains. Private stream
independence is established by contract tests; this single observation does not
establish a separate throughput benefit for that component.

An earlier three-run, twenty-second experiment of final-wait narrowing alone
measures medians 1006.35 versus 1019.55 FPS, with overlapping ranges. An earlier
single run showing an 11% gain must not be presented as a repeatable result.
Three alternating twenty-second observations of the complete change measure
device mode **979.45 FPS** (974.35–997.20) versus private mode **1068.75 FPS**
(1062.80–1096.20): a 9.1% median improvement. Every observation passes full-graph
validation. These shorter, cooler/hotter and alternating observations should not
be substituted for the final three-run 300-second measurements.

## Residual work and causal limits

The actual 1920x1088 decoded allocation has non-linear DRM modifier
`0x0200000028a01f04`. The current row-pointer HIP converter requires a linear
view, so passing the tiled pointer straight through would be incorrect. The
driver's public `VADisplayAttribCopy` reports zero advertised copy-mode bits.
This establishes a limitation of the current portable path, not an impossibility
of a future driver-specific or direct tiled-input backend.

A read-only interop observer of the ready/shared-stream implementation sees
29,490 producer surface waits totaling 0.335 seconds, linear-copy waits totaling
3.705 seconds, and converter default-stream waits totaling 3.789 seconds. Mux
default-stream waits total 1.657 seconds. These include startup and teardown;
concurrent totals overlap and cannot be added into elapsed wall time. Pipeline
throughput in this observation is 1152 FPS versus 1473.48 isolated provider
samples/s. Provider work itself takes about 0.814 ms/sample inside the busy graph,
versus about 0.679 ms/sample in isolation. Postprocessing is about 0.025 ms/sample.
This supports shared GPU contention and remaining conversion/copy work as
contributors, without claiming an exclusive attribution of the residual gap.

The first observer launch failed because libva was loaded with `RTLD_LOCAL` and
the observer's `RTLD_NEXT` lookup could not resolve it. It is rejected diagnostic
evidence. The fixed observer resolves the already-loaded module explicitly and
passes a 72-call stub test preserving all 36 failure statuses. The original
failed launch and its observer binary are retained and labelled.

The main [provider versus pipeline report](amd-provider-pipeline-parity.md)
contains the frozen baseline and completed final matched sustained comparison
in [PR #1006](https://github.com/grimen/mainstream/pull/1006). With this converter
change and the private output decoder together, B8 improves from 943.94 to
1,036.24 FPS across three 300-second runs, versus 1,456.20 matched provider
samples/s. That 9.8% combined gain does not isolate the converter contribution;
the 28.8% remaining gap is explicit. Historical evidence is never relabelled.

Native source closure matches 1,921 local source/header/CMake inputs, including
the frozen public headers. Seventeen actual converter link commands and plugin
ELF dependency records contain no closed-library inputs. The canonical boundary
script also returns clean, but scans zero build files in this CMake tree; that
empty scan is not offered as evidence of actual link coverage.

The [native evidence archive and audit](../../tests/perf/converter_stream_parity/results/20261203-native/AUDIT.json)
preserve 378 hashed files, the older runtime checkpoints, raw observations,
contract-test logs, read-only probes and the rejected attempts. The archive is
4,477,014 bytes, SHA256
`3e1f514d39b555575922e33a0b7cee1a15a59d73a823b8269440bed8476bf7a0`.
All accepted wait-comparison observations bind to their archived controller,
plugins and benchmark binaries; the failed first setup lacks a controller binding
and remains rejected. Large input assets and compiled engines are represented
by recorded digests rather than copied into the archive.
