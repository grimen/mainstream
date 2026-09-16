# Packet A9 — `libnvdsgst_meta` Clean-Room

**Model:** Kimi · **Wave:** 1 second wave (starts when A1 lands) · **Blocked by:** A1

## Objective
Implement `libnvdsgst_meta` — GstBuffer ↔ NvDsBatchMeta attach/extract helpers linked by ~78 fork components. CLEANROOM.md Tier-1 #2.

## Inputs (read-only)
- `includes/gstnvdsmeta.h` (frozen contract: 6 functions + GstMeta type)
- `docs/research/contracts/api-gstnvdsmeta.h.txt`
- A1's landed `src/libs/nvds_meta` (link it; do not modify)
- Fork call sites (Apache-2.0 evidence)

## Ownership
- `src/libs/nvdsgst_meta/**`, `tests/libs/nvdsgst_meta/**`

## Contract highlights (verify against header)
- GstMeta subclass registration (`nvds_gst_meta` type) with init/free/transform functions per GStreamer GstMetaInfo conventions
- `gst_buffer_get_nvds_batch_meta` / add variants; batch-meta lifetime tied to buffer; transform handling for buffer copies (deep-copy semantics via A1's copy chains)
- Probe-helper API surface per header

## Method
1. Tests first: attach→get roundtrip; buffer copy → meta deep-copy assertions (with A1 user-meta copy chains exercised); buffer unref → pool release observed.
2. Implement against GStreamer ≥1.24 GstMeta API.
3. Linker-oracle: link forked `gst-nvmsgconv` plugin against A1+A9 libs — undefined `nvds_*`/meta symbols must resolve.

## Verification gate (CI)
Unit+conformance green; linker-oracle clean for meta symbols; valgrind-clean attach/copy/free cycle in CI (GStreamer leaks here poison everything downstream).

## Done means
Forked plugins can attach and read batch meta purely on our libs.

## Forbidden
Modifying A1's lib or headers; GStreamer API version ifdef-ing beyond documented minimum; touching the buffer pool (A10).
