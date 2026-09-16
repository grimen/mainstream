# Muxer Contract — `nvstreammux`/`nvstreamdemux` (DS 9.1 fork sources)

**Feeds:** B3. Extracted from `src/gst-plugins/gst-nvmultistream2/` + `src/utils/nvstreammux/` (both open).

## Element properties (gstnvmultistream2, exact registration)

| Property | Notes |
|---|---|
| `batch-size` | frames per batch |
| `batched-push-timeout` | µs; partial-batch flush |
| `attach-sys-ts` | system vs stream timestamps (B3 parity item) |
| `sync-inputs` | input pacing |
| `num-surfaces-per-frame` | field-weaved/deinterlace interplay |
| `drop-pipeline-eos` | per-source EOS vs pipeline EOS |
| `frame-num-reset-on-eos` / `frame-num-reset-on-stream-reset` | frame numbering policy (Savant-relevant) |
| `config-file-path` | mux config file (below) |

⚠️ **Open verification for B3 day-1:** classic-era `width`/`height`/`live-source` (Savant sets `width`/`height` — SAVANT-CONTRACT §2) not found by static extraction in nvmultistream2 — they may live in a shared installer or the legacy compat shim. Action: `gst-inspect nvstreammux` on the T4 reference build → authoritative property list → reconcile (this doc updated then).

## `mux-config-file` format (MuxConfigParser.cpp — exact keys, 20)

INI, `[property]` + `[source-config-<id>]` groups:
`batch-size`, `max-num-frames-per-batch`, `max-same-source-frames`, `adaptive-batching`, `algorithm-type`, `enable-source-rate-control`, `priority`, `max-fps-{n,d}`, `min-fps-{n,d}`, `overall-max-fps-{n,d}`, `overall-min-fps-{n,d}` (per-source group prefix `source-config-`).
→ Fixture corpus: same A5 recipe; parser is forked/open — regression-tested, not reimplemented.

## Behavioral notes for parity (source-read)

- Batching policy: round-robin with `max-same-source-frames` cap + `adaptive-batching` (algorithm-type selects) — port exactly (B3 forbidden-list: no redesign).
- `drop-pipeline-eos=false` + per-source EOS handling is what Savant's fault-tolerance depends on.
