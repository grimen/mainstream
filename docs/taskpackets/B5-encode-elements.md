# Packet B5 — Encode Elements (VA / SW fallback)

**Model:** Codex/GLM · **Wave:** 2 · **Blocked by:** B1 (surfaces); vainfo matrix result (Phase 0) selects HW vs SW default

## Objective
Implement the closed encoder element contracts — `nvv4l2h264enc`, `nvv4l2h265enc`, **and `nvv4l2h26xenc`** (Savant uses the combined element) — over VA-API encode, with a transparent **software fallback** implementing the same property surface over x264enc/x265enc (parse-launch bin).

## Inputs (read-only)
- `docs/research/contracts/nvv4l2-properties.md` (29 extracted property rows: decoder + encoder tables)
- B1 surfaces (`nvbufsurface_va.h`); DESIGN.md §2 negotiation (feature-bilingual)
- Phase-0 vainfo matrix result (per spec §12.1 Tier-3 gate)

## Ownership
- `src/libs/gstelements/v4l2enc/**`, `tests/...` — three element registrations sharing one implementation core.

## Contract
- **All encoder properties** from the extracted table registered with NVIDIA names/types/defaults (`bitrate`, `control-rate`, `iframeinterval`, `preset-level`, `profile`, `idr-interval`, `insert-sps-pps`, `qp-range`, `vbv-size`, …). Properties not applicable to the chosen backend: accepted + mapped where possible, else accepted + logged-once no-op (never unknown-property).
- **HW path:** `vah264enc`/`vah265enc` wrapped; input via B1 surfaces (VA fast path) or DMABuf; property mapping table (e.g., `control-rate`→VA rate-control enum) committed as test fixtures.
- **SW path (fallback):** internal bin: `nvvideoconvert→videoconvert→x264enc/x265enc` (as needed) exposing the nvv4l2 surface; identical output caps (H.264/H.265 byte streams). Selected when: VA encode entrypoints absent (potential Instinct case) or `hw-encode=false` property.
- Sink caps negotiation upstream: NVMM-feature caps backed by B1; system-memory caps accepted (convert internally).

## Method
1. Property-parse fixtures from the extracted table (valid/boundary/invalid per TEST-ABI-SPEC §4).
2. HW path on RDNA3 (encode works there — validates everything except Instinct question).
3. SW path measured: 1080p30 x264 veryfast CPU cost recorded (feeds RELEASE notes guidance).
4. Caps/byte-stream parity tests vs T4 goldens where deterministic (SPS/PPS settings normalized).

## Verification gate
Three element names gst-inspect-identical property surface vs table; HW 1080p30 encode on RDNA3; SW fallback transparent in a Savant-shaped pipeline; on-box soak 1 hr.

## Done means
Savant sink path (`nvvideoconvert → nvv4l2h26xenc → …`) functional on AMD regardless of the Instinct vainfo outcome.

## Forbidden
Inventing properties; breaking property parity between HW and SW paths; touching decoder contracts (B-wave decode side is forked-element work, separately assigned).
