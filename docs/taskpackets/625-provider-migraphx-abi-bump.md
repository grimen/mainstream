# Packet 625 — restore the MIGraphX provider linker oracle

**Issue:** https://github.com/grimen/mainstream/issues/625
**Base/branch:** `integration/v0.1` → `packet/625` in its own worktree.
**Status:** CPU-only contract and verification; no GPU availability is required.

## Inputs and contract

- `src/libs/infer/providers/provider.h` declares `provider_compile_target(void)`; `src/libs/infer/providers/migraphx/provider_migraphx.c` defines it; `src/libs/gstelements/nvinfer/nvinfer_engine.c` calls it. These open in-tree sources establish that the export is intentional.
- `abi/provider_migraphx.sym` omits the symbol. A fresh build's `sh tools/linker-oracle.sh build` reports `ABI BREAK: provider_migraphx 1a2 > provider_compile_target` on `integration/v0.1`.
- `docs/research/TEST-ABI-SPEC.md` §2 permits additive exports in a minor version but requires an ABI-bump PR with migration notes and A8 ABI review. This is a prescribed ABI maintenance path, not a request for a new interface decision.
- #309/#626 and #355/#627 are waiting on this shared local gate.

## Ownership

- Own this packet file, `abi/provider_migraphx.sym`, and a concise migration note under `docs/research/` (or the repository's established ABI-change note location). `abi/` has A8 CODEOWNERS review; obtain that review for the ABI-bump PR. No architect call is needed to decide whether the symbol exists: both the declaration and consumer are already in-tree.
- Do not edit the frozen provider header, provider implementation, nvinfer consumer, other ABI golden files, or unrelated test/runtime trees. If the oracle reveals a second independent mismatch, link a follow-up instead of widening this packet.

## Test-first and local gate

1. Self-assign #625 and post the start comment. In a fresh `packet/625` worktree, capture the current exact-head linker-oracle failure before changing the golden.
2. Add or reuse a contract check that compares the provider's intended exported symbol to the ABI golden and fails before the update. The declaration/consumer, not the proposed golden, are the oracle.
3. Add only `provider_compile_target` to `abi/provider_migraphx.sym`, preserving the file's sorting/version format; record why the additive export is required and its compatibility impact in the migration note.
4. Run fresh local CMake/Ninja build, `sh tools/linker-oracle.sh build`, relevant provider/nvinfer tests, and boundary/lint checks. Record the commands and exact results in the PR. GPU tests are not required for this symbol-list correction.

## Done criteria

- The linker oracle passes on the exact PR head with no newly missing or removed symbols; the provider consumer still links and relevant local tests pass.
- The PR is explicitly marked `abi-bump`, includes the migration note and `Closes #625`, receives the required A8 CODEOWNERS ABI review plus independent cross-family review, and posts its link/results on #625. Once merged, #626 and #627 rerun their own exact-head gates.

## Forbidden actions

- Do not edit `includes/`, the two seam headers, provider code, or unrelated ABI symbols. Do not read or link EULA binaries or closed-set contents. Do not suppress the linker oracle or grant a blanket gate exception.
