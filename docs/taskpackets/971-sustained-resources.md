# Packet #971 — sustained AMD command-submission resources

**Issue:** #971  
**Branch:** `packet/perf-sustained-resources`  
**Priority:** P1  
**Effort:** L

## Contract

Diagnose and fix sustained-run command-submission ENOMEM from `OPTIMIZATIONS_1.md` without changing frozen headers or the public provider ABI:

- Reproduce on the optimized RX 7900 XT pipeline and identify resources that grow after warm-up.
- Keep HIP mappings, command-submission resources, file descriptors, and process memory bounded during steady-state inference.
- Keep a bounded per-converter cache keyed by VA display/surface ID and layout; recurring decoder surfaces reuse their HIP mapping and linear destination.
- Refresh synchronized source pixels into cached linear destinations on every frame; never reuse stale staged pixels.
- Preserve caller-owned DMABUF lifetime, map parameters, transform output, display lifetime, and final converter teardown.
- Fix the demonstrated resource owner rather than hiding the error or increasing system limits.
- Keep N16 scheduling/stalls and short-clip looping as separate follow-up work.

## Ownership

- `src/libs/gstelements/videoconvert/gstnvvideoconvert.c`
- `src/libs/gstelements/videoconvert/convert.c`
- `src/libs/gstelements/videoconvert/convert.h`
- `src/libs/gstelements/videoconvert/convert_vpp.c`
- `tests/libs/gstelements/videoconvert/test_nvvideoconvert_gpu.c`
- `docs/taskpackets/971-sustained-resources.md`

Do not edit `includes/`, `provider.h`, `nvbufsurface_va.h`, nvinfer, mux, tracker, or unrelated files.

## Tests first

Derive tests from the VA surface, GstBuffer, and converter ownership contracts:

- Recurring VA surface IDs reuse a bounded cached wrapper and linear destination rather than allocating per frame.
- Recycled VA inputs with changed pixels are synchronized and refreshed before conversion.
- Output conversion remains correct across raw, device, and DMABUF outputs.
- Converter teardown releases cached wrappers, linear VA surfaces, and display references; failed imports leave no partial entry.

No FPS assertions or sleeps in unit tests.

## Verification gate

- Focused provider and nvinfer tests on the RX 7900 XT.
- Native gates on the AMD host, serially for GPU tests.
- Record post-warm-up RSS, VRAM/GTT, file descriptors, and application allocation counts where available.
- Complete a 300-second single-source optimized run with no command-submission error and clean teardown.
- Do not claim N16 fairness, looping, or full NVIDIA parity from this packet.

## Done criteria

The growing resource is identified, regression and focused tests pass, the 300-second run and resource evidence are recorded, the PR contains `Closes #971` and `Refs #55`, and issue #971 plus Projects V2 are synchronized.
