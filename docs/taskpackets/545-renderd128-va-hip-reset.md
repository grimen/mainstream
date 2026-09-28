# Packet 545 — renderD128 VA decode plus HIP app stability

- Issue: https://github.com/grimen/mainstream/issues/545
- Architect request: https://github.com/grimen/mainstream/issues/564
- Branch: `packet/545` from the current `integration/v0.1` after this packet merges.

## Baseline and contract

The target is the RX 7900 XT at `/dev/dri/renderD128` with HIP GPU 0. Both
`deepstream_app_config` (including its single-source CLI and encoded-output
paths) and `test3_multiuri_fileloop` must use VA hardware decode, carry decoded
surfaces into the downstream HIP graph, and finish without a GFXHUB page fault,
GPU context reset, crash, timeout, or failed graph assertion. File-loop must
continue beyond its clip length without EOS. Software decode, mandatory host or
CPU processing, `MAINSTREAM_CPU_NVMM_ALIAS=1`, and renderD129 do not satisfy
renderD128 acceptance. Keep device selection explicit and verify the selected
VA decoder's device path, VAMemory output, and HIP GPU 0 work at runtime; a
passing process exit alone is insufficient evidence of hardware use.

PR #559 established the VAMemory negotiation/lifetime baseline with 50/50
strict four-source runs on each AMD render device. PR #588 restored that path
after subsequent merges and fixed VA-surface lifetime and device selection;
PR #593 fixed dimensionless RTSP H.264 caps. Preserve these merged behaviors.
The four-source result does not close this packet's app-config or file-loop
acceptance gap. Issue #545's smaller mux/inference graph failed on run 5, while
decode-only and decoder-to-mux repetitions passed. Treat decoder buffer
lifetime, synchronization, and VA/DMABUF-to-HIP interop as hypotheses to test,
not as an assumed root cause. Diagnose from open headers, Apache call sites,
public documentation, and runtime instrumentation only.

## Ownership and allowed files

This packet owns changes needed to fix the demonstrated failure **within these
exact additive trees**:

- `src/libs/surface/` — VA/DMABUF surface lifetime, mapping, and synchronization,
  excluding frozen `nvbufsurface_va.h`.
- `src/libs/gstelements/v4l2dec/`, `urisrcbin/`, `videoconvert/`, `mux/`, and
  `nvinfer/` — respectively decoder negotiation/lifetime, source looping,
  transfer/conversion, HIP batch composition, and inference consumption.
- `src/apps/mainstream-app/` — portable app graph construction, if the failure
  is in application sequencing; no NVIDIA sample source edits.
- Matching contract tests and their CMake registrations under
  `tests/libs/surface/`, `tests/libs/gstelements/v4l2dec/`,
  `tests/libs/gstelements/urisrcbin/`,
  `tests/libs/gstelements/videoconvert/`, `tests/libs/gstelements/mux/`,
  `tests/libs/gstelements/nvinfer/`, `tests/apps/deepstream_app/`,
  `tests/apps/test3_multiuri/`, and `tests/apps/gst_va_dmabuf/`.
- This packet brief, for evidence and a documented A8 scope correction only.

Thus #545 **may** make further decoder, converter, mux, inference, portable
application, and test changes after #559/#588, but only when the reproduced
failure and a contract-derived regression justify that specific tree. Do not
change all of them by default. The two CMake files registering
`deepstream_app_config` and `test3_multiuri_fileloop` are owned here so their
renderD129 lab overrides can be removed for normal renderD128 acceptance. If
evidence locates the cause outside this list, obtain an A8 packet amendment
before editing another owner's tree. Cross-family owners must review changes
in their trees; packet ownership alone does not waive CODEOWNERS.

## Tests before implementation

1. Reproduce the current target-device failure with serial runs and retain the
   failing command, iteration, test output, decoder factory/device, negotiated
   memory type, HIP device, and kernel reset evidence. If the intermittent
   failure does not reproduce, record the bounded baseline run and continue
   with a targeted failing regression derived from this contract.
2. Before runtime changes, add or strengthen tests for the observed failing
   boundary: VA H.264 on renderD128 produces VAMemory, the chosen decoder uses
   `/dev/dri/renderD128`, downstream mux/inference consumes the surface on HIP
   GPU 0, and app-config output and file-loop frame/EOS assertions hold. Cover
   the decoder-to-consumer lifetime or synchronization transition implicated by
   the diagnosis, including teardown/replay when relevant. Show the new
   regression fails on the unchanged baseline for the contract violation;
   do not mirror the eventual implementation or treat a SKIP as a pass.
3. Preserve focused strict four-source VA tests on both render devices, explicit
   renderD129 selection, CPU-alias compatibility as a separate non-acceptance
   control, and existing native HIP/mux and VA/DMABUF resident tests.

## Verification gate

1. Build on the AMD host. Remove the CTest renderD129 overrides for the two
   acceptance tests; inspect `ctest -N -V` to confirm neither injects 129.
   Run with `MAINSTREAM_VA_RENDER_DEVICE=128`, GPU 0, and the real host VA
   decoder. Before the repetition gate, register strict hardware assertions
   in both named CTest targets, enabled for every acceptance run without an
   opt-in test flag: require the VA H.264 decoder, VAMemory output, selected
   `/dev/dri/renderD128`, and downstream HIP work on GPU 0. The existing
   `TEST3_REQUIRE_VA=1` check in the separate four-source test is not enough.
   Either acceptance test must fail rather than SKIP when any required
   hardware evidence is absent.
2. Run **50 serial, non-skipped repetitions** of `deepstream_app_config` on
   renderD128, then **50 serial, non-skipped repetitions** of
   `test3_multiuri_fileloop` on renderD128. Use one CTest invocation per
   iteration, `--output-on-failure`, no `-j` or concurrent GPU workload, and
   save per-run results and hardware-selection evidence. Every iteration must
   pass; a reset, timeout, SKIP, or failed assertion restarts the gate after a
   fix. Cover app-config's CLI and encoded-output cases and file-loop's
   repeated-source behavior, not just the four-source strict test. For each
   iteration run `env MAINSTREAM_VA_RENDER_DEVICE=128 ctest --test-dir build
   --output-on-failure -R '^deepstream_app_config$'` or the same command with
   `'^test3_multiuri_fileloop$'`, respectively; confirm CTest's registration
   does not override that environment setting.
3. **After** both 50-run sequences, run the complete local hardware CTest
   suite serially (`ctest --test-dir build --output-on-failure -j1`) with zero
   failures. Record total passed/skipped/failed and why any optional SKIPs
   remain. The two acceptance tests and relevant hardware regressions may not
   SKIP. Also run focused renderD129 selection, four-source VA/VAMemory on
   128 and 129, native HIP/mux, and VA/DMABUF resident regressions; no required
   test may be hidden by device selection or a CPU fallback.
4. Run repository lint, linker oracle, boundary guard, and `git diff --check`.
   Report exact commands, device IDs, run counts, and results in the PR. Run
   units, linker oracle, and boundary guard locally as required by `AGENTS.md`;
   GitHub Actions results may be reported but are not the pre-1.0 merge bar and
   cannot substitute for the serial hardware gate.

## Done criteria and review

The cause is explained with evidence, the contract test failed before the fix
and passes afterward, both 50-run target-device sequences and the subsequent
full hardware suite pass, and renderD129 selection plus native HIP/mux behavior
remain functional. The PR links #545, records hardware proof and any skips,
and receives an independent cross-family review from a reviewer outside the
implementation family (especially for surface/decoder versus HIP/mux or app
changes). Green CI alone is not approval. Close #545 only after these gates
and review, without claiming PR #559's four-source runs as this acceptance.

## Forbidden

Do not edit `includes/`, either frozen seam header, closed-set material, or
NVIDIA-derived sample files; do not inspect EULA binaries. Do not change files
outside the listed trees without an A8 amendment. Do not replace hardware
acceptance with renderD129, software decode, a CPU alias, a mandatory host
copy, skipped tests, or concurrent GPU stress.
