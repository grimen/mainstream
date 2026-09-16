# Packet A10 — `libnvdsbufferpool` + `libnvdsgst_helper` Clean-Room

**Model:** GLM · **Wave:** 1 second wave (starts when A1 lands) · **Blocked by:** A1

## Objective
Two small, heavily-linked closed libs: the NvDs GstBufferPool (9 linkers) and the GStreamer helper utilities (67 linkers). CLEANROOM.md Tier-1 #3+#6.

## Inputs (read-only)
- `includes/gstnvdsbufferpool.h` (frozen: `gst_nvds_buffer_pool_new`, `_get_type`)
- `includes/nvdsgstutils.h` (frozen: `configure_source_for_ntp_sync`)
- Hidden cross-component API list: `docs/research/contracts/README.md` §A1 — the 76-symbol analysis; the load-bearing subset (`nvds_bin_bus_handler`, `nvds_get_current_utc_time`, latency-metrics family) has signatures derivable from Apache call sites
- A1 (and A9 once landed) — link, don't modify

## Ownership
- `src/libs/bufferpool/**`, `src/libs/gst_helper/**`, matching `tests/**`

## Method — linker-oracle IS your spec here
1. Build empty libs; attempt to link a broad set of forked plugins; the undefined-symbol set **enumerates the true API** (headers under-specify — audit found 76 hidden symbols).
2. For each discovered symbol: derive signature from Apache call sites; implement; document in `HIDDEN-API.md` (symbol, signature, semantics, call-site evidence).
3. Bufferpool: GstBufferPool subclass allocating buffers with A9 meta attached; NTP-sync helper per header; latency shared-memory API family per call sites.

## Verification gate (CI)
Linker-oracle clean across the full plugin set CI compiles; unit tests for pool sizing/reset semantics; hidden-API list frozen as golden file (new undefined symbol in later waves = CI failure pointing at you).

## Done means
The fork's plugin set links against zero closed helper libs (within CPU-compilable subset).

## Forbidden
Implementing surface/transform APIs (that's the B-wave); inventing symbols not demanded by the oracle; modifying build files (A0 owns them — request additions).
