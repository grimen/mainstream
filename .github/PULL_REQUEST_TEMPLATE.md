<!--
PR template = review gate (spec §11.1 / §15.2). Reviewers: check every box or reject.
Fast-pass reviewers: sections 1-3. Deep reviewers (Tier-1/interop): all sections.
-->

**Issue:** `Closes #<N>` *(required — packet issues auto-close on merge)*

## Ownership & contract
- [ ] Files touched are within my packet's ownership tree (CODEOWNERS agrees)
- [ ] No frozen/NVIDIA header modified (includes/ + the two seam headers)
- [ ] If any upstream file is modified (Class-B seam patch): prominent change-notice comment added in-file (Apache-2.0 §4.2) + patch added to patches/ series
- [ ] No closed-set link edge introduced (`check-link-edges` green)
- [ ] Tests were written from the contract BEFORE implementation (not mirrored from impl)

## Gate status
- [ ] Unit + conformance tests green (CPU CI)
- [ ] Linker-oracle: undefined-symbol set unchanged vs `abi/*.sym` goldens (or approved bump)
- [ ] Boundary-guard green; negative-build unaffected

## Anti-patterns (auto-reject — spec §11.1)
- [ ] No concurrent muxer/surface-allocator edits in this PR
- [ ] No stub-validated tests (tests assert contract semantics, not mock behavior)
- [ ] No "helpful fixes" in other packets' trees (linked issue instead)
- [ ] No behavioral redesign of forked/upstream code (port what the source does)

## Clean-room discipline (only for A1/A9/A10/B1)
- [ ] Inputs were only: open headers, Apache-2.0 call sites, public docs — nothing EULA-derived
- [ ] NVIDIA reference runs (if any) are black-box measurements only; no NVIDIA output is a test's expected result
- [ ] HIDDEN-API.md updated if new call-site-derived symbols implemented

## Review routing
- Generator model: ____  → reviewer model MUST differ (§15.2 rule 1)
- Risk tier: mechanical / clean-room / interop (determines fast-pass vs deep review)
