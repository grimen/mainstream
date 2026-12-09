# Packet #996 — Capture graphs before streaming admission

**Issue:** #996  
**Branch:** `packet/perf-graph-startup`  
**Priority:** P1  
**Effort:** M

## Contract and ownership

Integrate #993's private hidden capture admission helper into quiescent primary
startup. Graph creation is forbidden after streaming admission. Prepare enough
ordinary runs to obtain a completed graph, then seal on success or failure.
Replays and ordinary fallback remain synchronous. Unsupported configurations
stay ordinary; graph-disabled behavior is unchanged. Caller must arrange startup
before concurrent HIP work. Frozen headers and exported ABI stay unchanged.

Own `src/libs/gstelements/nvinfer/**`,
`tests/libs/gstelements/nvinfer/**`, and this packet. Stack on #994. #993 owns
the private provider helper and #984 owns microbenchmark/provenance integration.
Do not edit other trees or other packets. Run one native HIP workload at a time.

## Tests first and verification

Observe actual HIP capture/replay calls and startup scope admission. Require
capture during preparation, no admission or capture during numerical worker
inference, idempotent preparation, and sealed failure recovery. Preserve full
outputs, partial batches, pointer changes, aliases, independent contexts and
tensor metadata lifetime. Run provider and relevant nvinfer gates on RX 7900 XT,
then the real-model B8 pipeline that reproduced the frontend failure. No FPS
assertions. Short observations do not fill sustained or matched-load p99 gates.

## Done criteria

Tests and real-model pipeline evidence are reviewable, PR targets `main` with
`Closes #996` and `Refs #55`, and issue/PR/project state is synchronized.
Independent cross-family review is required. Final sustained, metadata, looping,
resource and latency acceptance remains #984.

## Native verification

The tests-first gate reproduced nineteen missing-startup/replay/failure-sealing
assertions. Primary startup now opens the hidden admission scope, executes two
ordinary warm runs plus capture/replay, and seals it before worker admission.
Graph preparation also runs when primary overlap is disabled. The private
preparation API takes an explicit startup flag; dynamic reload passes false.
Failed preparation seals the context and retries through ordinary execution.

Four graph-enabled nvinfer base/functional/scheduler/numerical-device gates pass
on RX 7900 XT (21.49 s). The native observer verifies actual capture during
preparation, at least 64 worker replays without new captures or scope openings,
full finite independent-context outputs including B8 padding, idempotent
preparation, failed warm-up sealing and ordinary dynamic preparation. Those
assertions run only with the switch set, which CTest does through the
`nvinfer_migraphx_device_graph` registration.

The real YOLO11n B8 pipeline retry completed at runtime `6b83637a`: all eight
sources progressed, each context captured once during startup and then reported
1,910 replays and zero fallbacks. #984 archives that evidence under
`results/20261203-graph-startup/`. It is a short observation and fills no
sustained or matched-load gate.

## Quiescent startup is the application's job

With `MAINSTREAM_MIGRAPHX_GRAPH=1` the element captures on every
READY->PAUSED start and treats that start as quiescent without checking it.
Start every nvinfer before any pipeline in the process streams. Restarting one
nvinfer, adding a second one or starting a second pipeline while other elements
do HIP work captures under the condition that broke the frontend. A model
reloaded while streaming is never captured; it runs ordinarily, and the element
logs that at INFO.
