# Packet B6 — OSD Bring-Up (forked plugin + HIP cuosd)

**Model:** GLM (integration) + Codex (A3 handoff) · **Wave:** 2 late / Phase 3 · **Blocked by:** A3 (HIP cuosd), A1/A9 (display-meta), B1 (surfaces)

## Objective
Wire the **already-open** OSD stack onto our runtime: forked `gst-nvdsosd` plugin + `libnvds_osd.so` (open) + A3's HIP-translated `nvll_osd`/cuosd renderer. No clean-room work — integration + GPU-path bring-up only.

## Inputs (read-only)
- Fork `src/gst-plugins/gst-nvdsosd/**` + `src/utils/nvll_osd_hip/**` (A3 output — read-only for this packet)
- `META-MODEL.md` §3 (display-meta counts are authoritative)
- B1 surfaces; PORTING-MATRIX (sync family for stream composition)

## Ownership
- `src/libs/gstelements/osd/**`, `tests/...`, `docs/osd-integration-notes.md`

## Contract
- Element `nvdsosd`, properties per fork source (`process-mode` 0=CPU/1=GPU, `display-text`, `display-clock`, `display-bbox`, `display-mask`, `font`…): unchanged names/defaults (fork code provides — we *keep* it, not redesign).
- **v1 CPU path is the default** (Cairo, matches current DS behavior on dGPU for text) — spec §8 decision: GPU text rendering deferred.
- **GPU path** (`process-mode=1`): A3's HIP kernels for rect/line drawing + mask blends; **text remains CPU-rendered into an atlas** uploaded to the surface (this is also what cuosd does internally — its text path rasterizes on CPU). Divergence-free: rely on A3 translation, not new text kernels.
- Batch-passthrough (batch meta untouched; display-meta consumed); input surfaces via B1; output = same buffer (in-place draw on HIP-mapped planes).

## Method
1. CPU-mode first on any AMD box (only needs B1 host-map): draw bbox/label fixtures → image-diff vs T4-generated OSD references (deterministic: fixed font, fixed metas).
2. GPU-mode on RDNA3: same fixtures through HIP path; image-diff with tolerance.
3. Clock/`display-clock` and mask paths exercised by fixture corpus; soak 1 hr.

## Verification gate
Image-diff fixtures pass CPU+GPU modes (tolerance per goldens policy); no batch-meta mutation (assert); goldens pipeline with OSD enabled runs end-to-end.

## Done means
Spec §8 (OSD) delivered; deepstream-test1-style samples render frames + boxes on AMD.

## Forbidden
Rewriting cuosd behavior; new GPU text pipeline; modifying A3's translated tree (issues to A3).
