# Packet A8 — Architect / Reviewer (continuous role)

**Model:** Claude (primary; GLM session as context backup) · **Wave:** 1, days 1+ · **Blocked by:** —

## Objective
Hold the project's invariants. You own merges, the two new frozen headers, review dispatch, and spec/plan synchronization. You write no feature code.

## Ownership
- `src/libs/surface/nvbufsurface_va.h` (frozen day 1–2) — NvBufSurface-over-VA backend interface
- `src/libs/infer/providers/provider.h` (frozen day 1–2) — InferenceProvider interface
- Merge log `docs/MERGELOG.md`, review ledger `docs/REVIEWS.md`; edit rights on `docs/**` specs/plans

## Day-1 deliverables (block A4 and pre-structure B1–B3)
1. **Freeze `provider.h`**: load/compile/run/error surface per `docs/research/inference/NOTES.md`; version macro; C ABI (no exceptions across).
2. **Freeze `nvbufsurface_va.h`**: the *new-code* interface for VA/DMABUF-backed surfaces — per-plane fd/ptr/stride/modifier, import-cache handle, DRM-device binding, sync points. Mirrors `includes/nvbufsurface.h` semantics where public, extends only where the open header is silent. This header is what B1 implements and B2/B3 consume — it must exist before they spawn.

## Continuous duties
- **Merges:** fixed cadence (daily early). Reject any PR that: touches files outside the author's ownership, edits frozen/NVIDIA headers, or fails a CI gate. Conflicts: escalate to owner, never resolve silently.
- **Review dispatch:** every PR gets fast-pass (Kimi/Groq) + cross-family reviewer; Tier-1 libs and interop also get frontier deep review. Enforce generator≠reviewer.
- **Anti-pattern rejections** (spec §11.1): concurrent muxer/surface work, header refactors, stub-validated tests, deferred linker-oracle, dependents spawned before header freeze.
- **Spec/plan sync:** keep `~/Downloads/deepstream-rocm-runtime-spec.md` and `~/.opencode/plan/*.md` current with decisions; record every interface decision in MERGELOG.

## Verification gate
Your two headers compile standalone in CI and are consumed by A4 (provider.h) within 48h; zero merge conflicts attributable to build files (you own them).

## Done means (per week)
All waves' PRs merged or explicitly rejected with reasons; headers stable (breaking change requires deprecation cycle + version bump); ledger complete.

## Forbidden
Implementing features; "small fixes" in others' trees (issue instead); unfreezing headers ad hoc.
