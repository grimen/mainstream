# Pre-Implementation Research — Index & Results

**Date:** 2026-09-16 · All items executed without GPU (Apple Silicon host). Companion to `~/deepstream-audit/deliverables/` (audit) and `~/.opencode/plan/` (plans).

| # | Item | Result | Where |
|---|---|---|---|
| 1 | Clean-room API inventory | 63+6+1+2+1+3+22+14+9 functions, 84 structs extracted; 76 hidden cross-component symbols identified (linker-as-oracle strategy defined) | `contracts/README.md` + `contracts/api-*.txt` |
| 2 | nvinfer config grammar | 114 unique keys (INI+YAML parsers) → test fixtures | `contracts/nvinfer-config-keys.txt` |
| 3 | Closed-element contracts | `nvvideoconvert` full table (13 props + format matrix); `nvvideo4linux2` URL recorded for impl-time | `interop/DESIGN.md` §5 |
| 4 | NvMOT ABI | 9 entry points, 19 structs; tracker design fixed (IOU→SORT→ByteTrack, CPU-implementable now) | `contracts/nvdstracker.h` + §A3 |
| 5 | Golden-metadata conformance | msgconv-JSON corpus diff design; deterministic-first phasing | `contracts/README.md` §A5 |
| 6 | pyds surface | 13 binding modules mapped; hot-function census → pyds-lite cut defined | `contracts/README.md` §A6 |
| 7-11 | **Interop design** | Full zero-copy path validated against rocDecode source (per-plane export → OpaqueFd import; **linear-modifier trick**); va plugin negotiation facts (`memory:VAMemory` + `GstVaDmabufAllocator`, surface-extraction API); bilingual-feature strategy; transform op matrix; spike exit criteria | **`interop/DESIGN.md`** |
| 12-13 | Inference prep | MIGraphX C API (251 fns, header saved), compile-mode strategy, ORT-MGX-EP packaging, 4-model validation matrix + scripts | `inference/NOTES.md` |
| 14 | Savant/pyds gap | DS 7.1 pin, `nvv4l2h26xenc` contract requirement, pyds-heavy usage confirmed | `ecosystem/NOTES.md` §1-2 |
| 15 | CI topology + workflow | T4-hosted reference/negative-build/goldens workflow drafted; AMD = self-hosted + rented | `ecosystem/NOTES.md` §4, `ci/nv-reference.yml` |
| 16 | Naming | **decided: `mainstream`** (free on PyPI+GitHub; legal pass pending) | `ecosystem/NOTES.md` §3 |
| 17 | Benchmarks | No public MIGraphX-vs-TRT detection head-to-head; ours will be primary; NVIDIA DS perf guide citable for reference side | `inference/NOTES.md`, `ecosystem/NOTES.md` §5 |

**Reference repos cloned to `../refs/`:** deepstream_python_apps, Savant, gst-plugins-bad (va subset), rocm-systems (rocdecode subset).

## Additional specs (added 2026-09-17 — the 12-item no-GPU backlog, complete)

| Doc | Item |
|---|---|
| `../taskpackets/S-interop-spike.md`, `B1-nvbufsurface-va.md`, `B2-nvvideoconvert.md`, `B3-muxer-parity.md`, `B4-migraphx-functional.md` | #1 B-wave packets cut |
| `contracts/nvbufsurface_va.h`, `contracts/provider.h` | #2 proposed frozen headers (A8 ratifies) |
| `PORTING-REBASE.md` | #3 fork-maintenance/rebase policy |
| `TEST-ABI-SPEC.md` | #4 test tiers + ABI stability |
| `contracts/PORTING-MATRIX.md` | #5 function-level surface/transform matrix (36 fns) |
| `contracts/nvv4l2-properties.md` | #6 decoder/encoder property tables (29 rows from DS docs) |
| `contracts/pyds_lite.pyi` | #7 pyds-lite API contract (+2 Savant additions: `get_ptr`, `alloc_custom_struct`) |
| `BENCHMARK-SPEC.md` | #8 benchmark methodology |
| `RELEASE-POLICY.md` | #9 release/packaging/compat policy |
| `ecosystem/SAVANT-CONTRACT.md` | #10 Savant bring-up contract |
| `MULTI-GPU.md` | #11 multi-GPU design (open Q #2 closed on paper) |
| `SECURITY-FUZZ.md` | #12 security/fuzz policy |

## Ladder round 2 (2026-09-17 — Tier 1+2+3 complete)

| Doc | Item |
|---|---|
| `ROI-SECONDARY-DESIGN.md` | A — ROI/secondary inference design (v0.1's blind spot, closed) |
| `contracts/META-MODEL.md` | E — metadata model semantics for A1/A9 |
| `ELEMENTS.md` | F — generated 27-element inventory (via `../repo-skeleton/tools/gen-elements.py`) |
| `PORTING-REBASE.md`… (prior round) | — |
| `../taskpackets/B5-encode-elements.md`, `B6-osd-bringup.md`, `A11-trackers-sort-bytetrack.md` | B, C + Phase-3 tracker packets |
| `../taskpackets/spikes/` | D — 4 compile-ready spike programs + common harness |
| `../repo-skeleton/` | G — A0's day-one files: guard scripts, spawn-packet, CODEOWNERS, PR template, 3 CI workflows, elements generator |
| `REVIEW-CHECKLISTS.md` | fast-pass/deep review templates + linker-oracle harness mechanics |
| `TIER3-NOTES.md` | GstAnalytics bridge, observability, fuzz extension, migration outline, ds-app runbook skeleton, naming criteria |

## Residuals round (2026-09-17 — items 1–7; speccing now COMPLETE)

| Doc | Item |
|---|---|
| `contracts/MUX-CONTRACT.md` | 1 — muxer element props (9) + mux-config keys (20) + classic-props verification flag |
| `contracts/dsapp-config-keys.txt` | 2 — deepstream-app config corpus (270 keys) |
| `ecosystem/SAVANT-CONTRACT.md` §5 addendum | 3 — adapters audit: in-repo, surface fully covered by B5/decode (no gap) |
| `inference/models/` + `inference/models-op-inventory.txt` | 4 — models downloaded+hashed (yolo11n, yolo11n-seg, resnet50-v2-7); **static op inventory: max 22 op types, yolo11n has dynamic dims → compile-per-shape policy validated** |
| `AMD-BOX-SETUP.md` | 5 — dev-box build + ROCm install + day-1 checklist |
| `TRACKER-LICENSES.md` | 6 — **GPL/AGPL contamination confirmed** (SORT/deep_sort/boxmot); clean path = papers + MIT ByteTrack |
| `GOLDENS-NORMALIZATION.md` | 7 — field-by-field strip/round table from nvdsmeta_schema.h |

## What this research changed vs. the plan

1. **Interop risk downgraded**: rocDecode demonstrates the exact VA→HIP path works in production; we have the reference code and the linear-modifier trick. The spike is now *measurement*, not *discovery*.
2. **Negotiation strategy fixed**: bilingual `memory:VAMemory` / `memory:DMABuf` elements; public surface-extraction APIs suffice (no allocator hacks).
3. **pyds-lite and NvMOT trackers are startable today** (pure CPU work, no hardware dependency).
4. **Encode contract note**: must implement `nvv4l2h26xenc` (combined element) — Savant uses it; register all three names.
5. **Tier-1 clean-room gets a verification oracle**: link forked plugins against our libs and let undefined-symbol errors enumerate the true API (headers under-specify; 76 hidden symbols found).

## Remaining pre-implementation work when hardware arrives

| Hardware | Task |
|---|---|
| AMD (any RDNA3+) | DESIGN.md §6 spike (zero-copy round-trip, modifier A/B, multi-GPU guard, import-cache) |
| AMD Instinct | vainfo encode matrix (risk #3), MIGraphX compile/perf, VCN throughput |
| NVIDIA (CI T4 counts) | negative-build boundary assertion, golden corpus generation |
| None | Tier-1 clean-room code, NvMOT trackers, pyds-lite, compile scripts — all startable now |
