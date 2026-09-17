# Project Status — 2026-09-17

**One-page state of the world.** Read this first if you're landing on the repo cold.
Maintained by A8. Update on every milestone.

## Where we are

**Phase: end of Tier-0 (no-GPU work) → awaiting AMD hardware for Phase 2 (B-wave).**

All work that can be done without an NVIDIA or AMD GPU has been specced, implemented,
tested, and merged. The project went from concept to 13 merged code PRs in one day.

## What's done

| Layer | State | PRs |
|---|---|---|
| Specification | v0.2 — architecture, phases, hardware matrix, AI-assisted strategy (§1–16) | docs/SPEC.md |
| EULA boundary audit | Executed: fork-and-transplant confirmed, closed set bounded (14 libs + 3 element families) | docs/audit/ |
| Research corpus | ~30 artifacts: interop design, contracts, porting matrix, meta model, ROI design, policies | docs/research/ |
| Task packets | 19 (A0–A11, S, B1–B6) — self-contained, with budget + fleet setup | docs/taskpackets/ |
| Legal workup | Apache-2.0 compliance verified; trademark pre-screen; EULA boundary review; counsel brief | docs/legal/ |
| **`libnvds_meta`** | 63 functions, 57-symbol ABI, 11 test groups green | #20 |
| Seam headers frozen | `nvbufsurface_va.h` + `provider.h` | #22 |
| **`libnvdsgst_meta`** | GstMeta registration/transform/extract | #21 |
| **Goldens harness** | normalizer + tolerant parity diff (core) | #23 |
| **nvinfer config corpus** | 138 fixtures, 100% key coverage | #24 |
| **NvMOT IOU tracker** | full ABI, 8 test groups | #25 |
| **`pyds_lite` v0** | ctypes bindings over accessor shim | #26 |
| **MIGraphX provider core** | cache/policy/lifecycle, mockable boundary | #27 |
| **`gst_helper`** | bufferpool + hidden symbols + latency family (ported, not clean-room — audit correction) | #28, #31 |
| ABI goldens + linker-oracle | 81 symbols across 5 libs, CI-enforced | #32 |
| cpu-ci green | all four gates pass on GitHub runners | #35 |
| Dev environment | `.editorconfig`, `.clang-format`, `Justfile`, `.gitattributes`, `.env.example` | #37 |
| Format/lint | clang-format + ruff + shellcheck on additive paths (`just fmt` / `just lint`) | |
| Branch protection | `integration/v0.1`: no force-push, PR-required | — |

## What's next (and what blocks it)

| Item | Blocked by | Issue |
|---|---|---|
| Claude-lane deep reviews (8 PRs) | a Claude session (deliberately parked) | #33 |
| **S: VA↔HIP interop spike** | first AMD GPU box | #34 |
| B1 `NvBufSurface`-over-VA | S results | #34 |
| B2 `nvvideoconvert`, B3 muxer, B4 MIGraphX functional, B5 encode, B6 OSD | B1 | #34 |
| T4 golden corpus capture | T4 runner label registration (2 min) | — |
| go-public flip | counsel L2-2 + L2-3 (DR-001 gate) | docs/GO-PUBLIC.md |

## Key decisions (full trail in spec + decision records)

| Decision | Where |
|---|---|
| Fork-and-transplant (not clean-room, not translation layers) | SPEC §1 |
| DS 9.1 API baseline | SPEC §2 |
| ROCm-first, Intel-ready (VA-API core + provider interfaces) | SPEC §2 |
| Project name: `mainstream` (pending legal) | SPEC §16 / ecosystem NOTES §3 |
| Private until DR-001 gate | docs/GO-PUBLIC.md |
| BMAD assessed — not adopted (story-template borrowings noted) | conversation (not committed — see note) |
| Herdr + GitHub fleet (§15.3) | SPEC + SETUP.md |
| Cloud thinks, M5 verifies (no local inference) | conversation (not committed — see note) |

**Note:** the last two decisions are in the conversation trail but not in a committed doc.
If they matter for continuity, cut them into decision records (A8's call).

## Repository state

```
main              = NVIDIA v9.1.0 (full history) + our commits (linear, replayable)
integration/v0.1  = 13 squash-merged PRs (all Tier-0 work)
abi/              = 5 symbol goldens (CI-enforced)
docs/             = spec, audit, research, packets, legal, plans, decision records
tools/            = boundary-guard, linker-oracle, goldens, spawn-packet, generators
.github/          = cpu-ci (green), nv-reference (manual until T4), CODEOWNERS, PR template
```

## Scoreboard

- **13 merged code PRs** (all test-first, ASAN-clean, contract-derived)
- **81 exported ABI symbols** frozen and CI-gated
- **Zero open PRs** · 2 tracking issues (#33 reviews, #34 hardware)
- **CI green** on GitHub runners (cpu-ci: units + boundary + oracle + bindings)
- **Zero known design questions without an artifact**
