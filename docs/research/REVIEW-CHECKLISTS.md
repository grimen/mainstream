# Review Checklists + Linker-Oracle Harness (A8 tooling)

## Fast-pass review (Kimi/Groq lane; ~80% of PRs; target < 15 min)

1. PR template boxes all checked? Ownership/CODEOWNERS clean?
2. CI green (cpu-ci: units, ABI golden diff, boundary-guard, linker-oracle)?
3. Anti-pattern scan (§11.1 list): the four auto-rejects present?
4. Diff smells: files outside tree, header edits, build-system edits (A0/A8 only), new deps?
5. Tests: do they assert *contract* semantics (or mirror the implementation)? Spot-check one failure path by mentally reverting the impl — would the test still pass? If yes → reject.

## Deep review (Claude/Codex lane; Tier-1 clean-room + interop only)

All of fast-pass, plus:
1. **Pool/lifetime audit** (A1/A9/A10): every acquire has a release path incl. error paths; copy-chains honor registered user copy/release funcs; no `free()` on pool metas.
2. **ABI**: struct offsets touched? (any edit near public structs = ABI review regardless of golden diff).
3. **Clean-room provenance**: HIDDEN-API entries cite call-site evidence; nothing smells like decompiled structure (field ordering intuitions that aren't in headers).
4. **Interop** (B1/S): device/fd ownership on error paths; import-cache invalidation; sync semantics per spike findings; no implicit cross-device copies.
5. **Concurrency**: meta-lock scope; stream/syncobj composition vs upstream transforms.
6. Verdict must be written to `docs/REVIEWS.md` ledger (one line: PR, reviewer-model, tier, verdict, notes).

## Linker-oracle harness (mechanics for A0 to implement, spec'd here)

```
tools/linker-oracle.sh <src-root>:
  1. build clean-room libs → lib/ (empty stubs for not-yet-landed packets)
  2. for each CPU-compilable forked consumer plugin (list in abi/consumers.list):
       attempt link:  cc -o /dev/null objs... -L lib/ -l<nvds_meta> ...
  3. collect ALL undefined symbols matching ^nv(ds|buf) across failed links
  4. emit sorted list to stdout; exit 0 always (CI diffs vs goldens)
Golden files:
  abi/undefined-allowed.txt   — expected residue (cross-packet deps, e.g. B1 not landed)
  abi/<lib>.sym               — exported surface per lib (nm -D)
Rules: residue shrink = fine; residue growth = PR introduces missing impl → fail;
       exported-symbol change = ABI bump path (TEST-ABI-SPEC §2).
```

Startup order note: run the oracle from A1's first PR onward — the undefined list is discovered *empirically*, then frozen as the golden. This is the §A1 "linker-as-oracle" strategy operationalized.
