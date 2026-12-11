# Test & ABI-Stability Specification

**Consolidates:** the four CI gates + coverage/asan/abi policy. "DeepStream-compatible" becomes a measurable claim.

## 1. Test tiers

| Tier | What | Runs where | Blocking? |
|---|---|---|---|
| **T1 unit** | Per-function/per-property tests written *from the frozen contract first* (headers, DS docs tables, PORTING-MATRIX rows) | CPU CI (amd64 container) | yes |
| **T2 conformance** | Clean-room lib behavior vs semantics derived from Apache call sites; HIDDEN-API golden list | CPU CI | yes |
| **T3 linker-oracle** | Link forked consumers against our libs; undefined-symbol diff vs HIDDEN-API goldens | CPU CI (compile-only) | yes |
| **T4 boundary** | check-link-edges vs CLOSED-SET.md + negative-build on T4 runner | CI | yes |
| **T5 goldens parity** | msgconv-JSON corpus diff vs T4-generated reference (strict mode; statistical for tracker pipelines) | T4 CI ⇄ AMD box | yes (parity milestones) |
| **T6 integration/perf** | Pipeline runs, soak, benchmarks | AMD boxes | release gates |

## 2. ABI stability (the compatibility promise)

Per clean-room lib, three machine-checked invariants:
1. **Symbol surface**: exported-symbol list frozen as golden file (`abi/<lib>.sym`); CI `nm -D` diff — additions allowed in minor, removals never (until 2.0).
2. **Struct layout**: `offsetof`/`sizeof` static asserts for every public struct field (compiled against NVIDIA's headers — layout truth is theirs).
3. **Enum values**: value-equality asserts (renumbering = ABI break even if names same).
Golden files change only via A8-approved `abi-bump` PRs with migration notes. Which exports are ABI (namespaces `nvds_`, `Nv[A-Z]`, `gst_nv`, `provider_`; test counters use `mainstream_test_` and are not ABI) and how the T4 guard covers the CMake tree: [contracts/DECISION-ABI-ORACLE-BOUNDARY.md](contracts/DECISION-ABI-ORACLE-BOUNDARY.md). The typo-alias rule (PORTING-MATRIX) applies: callers' linked symbols are the ABI, typos included.

## 3. Memory & thread hygiene

- ASAN+UBSAN on all T1/T2 CPU jobs (clean-room libs and bindings mandatory; ported plugin code best-effort until HIP-aware tooling).
- Valgrind memcheck on attach/copy/release cycles for meta + gst-meta + bufferpool (A9/A10 gates) — leaks here poison everything downstream.
- ThreadSanitizer spot job on meta locks (A1) monthly (known-flaky allowlist documented).

## 4. Coverage floors

| Area | Floor |
|---|---|
| Tier-1 clean-room libs (A1/A9/A10) | 90% line / 100% of contract functions ≥1 test |
| Provider + cache logic (A4) | 85% line |
| Element property parsing (B2 etc.) | 100% of properties, valid+invalid |
| Forked/port code (B3) | regression-based (goldens) not line-% — upstream code, not ours to blanket-test |

## 5. Determinism policy (goldens integrity)

- Corpus generation pinned: sample videos + model hashes + config hashes + seeds recorded in manifest.
- Float tolerance 1e-4 relative, applied per-field-type allowlist; anything else must be bit-exact.
- Normalization may strip wallclock/frame-tick only (A6 boundary). A normalization change to force a pass = integrity violation; requires A8 sign-off + ledger entry.

## 6. Test-first enforcement

T1 tests are authored from the contract *before* implementation (packets mandate it); CI can't verify authorship order, so review does: a PR whose tests were demonstrably written against the implementation (mirror-tests) fails review — cross-family reviewers are briefed on this specifically.
