# Packet #967 — provider steady-state I/O and tracker mask overhead

**Issue:** #967  
**Branch:** `packet/perf-provider-1`  
**Priority:** P1  
**Effort:** M

## Contract

Implement the first low-risk optimization slice from `OPTIMIZATIONS_1.md` without changing any frozen header or public provider ABI:

- A warmed provider must not re-read/re-hash the model file on each run, and must cache device-program resolution and output names. Parameter-binding metadata and persistent output/scratch capacity are follow-up optimization work.
- Preserve content-based on-disk cache identity, output lifetime, changing input pointers, error handling, and host/device behavior.
- IOU must not allocate/zero mask storage. MaskTracker must retain the storage required by its contract.

## Ownership

- `src/libs/infer/providers/migraphx/provider_migraphx.c`
- `src/libs/infer/providers/migraphx/mgx_api.h` only if an internal instrument requires it
- `src/libs/gstelements/nvtracker/gstnvtracker.cpp`
- `tests/libs/infer/providers/migraphx/test_provider.c`
- `tests/libs/infer/providers/migraphx/CMakeLists.txt`
- `tests/libs/gstelements/nvtracker/nvmot_subbatch_mock.cpp`
- `tests/libs/gstelements/nvtracker/test_nvtracker.c`
- `tests/libs/gstelements/nvtracker/CMakeLists.txt`
- `tests/libs/tracker/masktracker/test_masktracker.cpp`
- `tests/libs/tracker/masktracker/test_masktracker_gpu.cpp`
- `docs/taskpackets/967-performance-provider.md`

Do not edit `includes/`, `provider.h`, `nvbufsurface_va.h`, or unrelated files. Do not change provider threading or synchronization semantics in this packet.

## Tests first

Derive tests from the existing provider contract and tracker behavior:

- Repeated warmed runs perform no model-file digest/output-name reads.
- Model content identity and cold/warm cache behavior remain unchanged.
- IOU processing allocates no mask storage.
- MaskTracker still allocates and receives usable mask slots.

Use counters/hooks only where they expose observable contract behavior; no FPS assertions.

## Verification gate

- Build and run the focused provider/nvtracker/MaskTracker tests.
- Run `just test` / `just gates` on the AMD host, serially when GPU tests are active.
- Re-run the YOLO11n B1/B4/B8/IOU benchmark against the existing baseline with the same model, video, configs, and telemetry.
- Report run spread and correctness; do not claim parity from this packet.

## Done criteria

Tests and gates pass, the AMD benchmark is recorded, the PR contains `Closes #967` and `Refs #55`, and issue #967 plus Projects V2 are synchronized.

## ABI observer correction (2026-12-03)

Completion audit found that the original test counter getters added two
`provider_` symbols beyond clean main, contrary to this packet's unchanged-ABI
contract. Tests-only `8d0294ab` observes model opens through the test executable's
linker wrapper. The optimized provider passes this boundary check; immutable
clean main `4cdc3522` fails exactly the warmed model-I/O assertion. Production
cleanup `d00ecb5c` removes the getters and counters without changing frozen
headers or goldens. CPU symbol comparison changes from two extra symbols to an
exact match with clean main.

The combined runtime `90810df3` preserves subsequent thread-local error handling
and passes 13 native provider/graph/primary/parser/device checks. Its complete
provider archive also matches clean main's public symbol set. All 388 runtime
source hashes match the stacked #1000 branch. A fresh sustained pipeline,
provider and resource/loop queue is running under #984; earlier measurements
retain their original build identities.
