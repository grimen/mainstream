# Packet #980 — Stream-scoped MIGraphX execution

**Issue:** #980  
**Branch:** `packet/perf-migraphx-async`  
**Priority:** P1  
**Effort:** M

## Contract

Implement Phase 4.2 of `OPTIMIZATIONS_1.md`: invoke `migraphx_program_run_async` on an explicitly controlled HIP stream and wait for that same stream before synchronous `provider_run` returns.

- Preserve `provider.h`, all frozen headers, and the public provider ABI.
- Bind the deployed async symbol from the public MIGraphX C API and pass its documented HIP stream selector.
- Never wait on an unrelated stream or the whole device on the async execution path.
- Retain the legacy synchronous path when async execution is unavailable.
- Preserve input/output lifetime, cache behavior, cleanup, and error propagation.
- Keep execution state bounded and protect shared stream state; do not add worker threads or queues.

## Ownership

- `src/libs/infer/providers/migraphx/provider_migraphx.c`
- `src/libs/infer/providers/migraphx/mgx_api.h`
- `tests/libs/infer/providers/migraphx/test_provider.c`
- `docs/taskpackets/980-migraphx-async.md`

Do not edit frozen headers or unrelated providers/elements.

## Tests first

Derive tests from synchronous `provider_run` completion semantics and the public MIGraphX C API:

- Async execution receives the exact stream passed to its completion wait and the HIP selector.
- Successful execution returns outputs only after a successful same-stream wait.
- Invocation and synchronization failures propagate; no successful output is reported.
- The required-symbol table contains `migraphx_program_run_async` and the clean-room public header declares it.
- Existing provider cache, output-lifetime, batching, and fallback tests remain green.

No FPS assertions or sleeps in unit tests.

## Verification gate

- Strict provider build and focused provider/nvinfer tests on RX 7900 XT, serially for GPU tests.
- Verify the deployed library exports the async symbol and the real execution path uses it.
- B1/B4/B8/IOU regression benchmarks with clean teardown and no Mesa errors.
- Sustained inference run with bounded resources.

## Done criteria

Same-stream completion and failure tests pass, real MIGraphX execution is validated, benchmarks show no unexplained regression, the PR contains `Closes #980` and `Refs #55`, and issue #980 plus Projects V2 are synchronized.

## Result

The provider now uses one HIP stream per MIGraphX program, with per-stream locking and same-stream completion before synchronous `provider_run` returns. The deployed ROCm library exports `migraphx_program_run_async`; real execution established that its selector is `ihipStream_t`. Host/reference execution retains the legacy synchronous path, and missing async support falls back without requiring HIP. Program destruction releases its stream, invocation/wait failures propagate with output cleanup, HIP binding is serialized, and raw error text uses thread-specific storage.

Validation on RX 7900 XT:

- Mock same-stream success, selector, invocation-failure, wait-failure, and symbol tests passed.
- `provider_migraphx`, `provider_migraphx_functional`, and real `nvinfer_migraphx_device` passed serially on the final code. The real device test initially rejected `hipStream_t`, then passed with `ihipStream_t`.
- Codex `gpt-6.1-sol` xhigh approved the final diff after review fixes for reference fallback, PIC-safe error storage, and partial stream-creation cleanup.
- Thirty-second regression cells completed cleanly with zero Mesa errors: B1 163.38, B4 144.82, B8 147.30, and B4+IOU 144.93 aggregate FPS, within normal variation of the preceding packet.
- The final binary completed a 300-second B1 run with clean teardown and zero Mesa errors. Last-30 throughput was 160.367 FPS; second-half RSS ranged 977,092–980,556 KiB, VSZ ranged 14,277,528–14,281,624 KiB, and FD count stayed at 57.
- Evidence: `/home/jonas/Dev/mainstream/.cache/benchmarks/20261202-040128/amd/n1_b1_tracker0/run981*` on `amd-test-host`; regression evidence is in each cell's `run980*`.

Formatting checks on all changed C/header files and the link-boundary guard passed. No frozen header or public provider ABI changed.
