# Tracker Reference License Audit (pre-verification for A2/A11)

**Checked 2026-09-17 via GitHub API/raw LICENSE.** A11's provenance rule resolved up front — the contamination risk it warned about is **confirmed real**.

## Verdict table

| Reference | License | Usable? |
|---|---|---|
| `ifzhang/ByteTrack` | **MIT** | ✅ reference-clean (algo + reference code) |
| `abewley/sort` (original SORT) | **GPL-3.0** | ❌ no code reference — **paper + clean-room equations only** |
| `nwojke/deep_sort` | **GPL-3.0** | ❌ same |
| `mikel-brostrom/boxmot` | **AGPL-3.0** | ❌ aggregated-library risk — do not link, do not port |
| `ultralytics/ultralytics` | **AGPL-3.0** | ❌ for *code*; ONNX model files we downloaded are standalone weights (usage per their model license — verify if redistributing; fine for internal testing) |

## License-clean implementation path (A2/A11 constraint)

1. **IOU (A2):** trivial, no reference needed — implement from NvMOT semantics.
2. **SORT (A11):** implement Kalman + Hungarian from the 2016 SORT paper (arXiv 1602.00763) and standard textbook equations; **cite paper, not repo**. Hungarian: implement or use Apache/MIT linear-assignment lib.
3. **ByteTrack (A11):** paper (arXiv 2110.06864) + MIT reference repo — both usable.
4. **DeepSORT/BoT-SORT (Phase 4+):** papers only; ReID features via our own provider path.

Provenance file required in each tracker packet: every algorithmic element → source (paper §, equation) or (MIT repo file). No GPL/AGPL file may appear in `git log --follow` of tracker sources — CI grep guard mirrors `check-link-edges` pattern (add `check-license-edges.py` when A11 starts).

## A11 implementation provenance (2026-09-19)

| Element | Source | Notes |
|---|---|---|
| Kalman 8-state `[cx,cy,w,h,vx,vy,vw,vh]` | SORT paper §3 (constant-velocity); width/height tracked directly instead of scale/aspect | documented divergence |
| Hungarian on IOU cost `1-iou` | textbook Kuhn–Munkres; SORT paper assignment | no GPL SORT repo |
| ByteTrack two-stage high/low thresh | ByteTrack paper §3.1; MIT-clean conceptually | no YOLOX/ByteTrack source copied |
| ReID | not implemented | reserved no-op |
