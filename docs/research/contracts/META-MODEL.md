# NvDs Metadata Model — Semantics Spec (for A1/A9 implementers)

**Contract of record:** `includes/nvdsmeta.h` + `gstnvdsmeta.h` (frozen). This doc is the *behavioral model* behind the 63+6 functions (inventories: `api-nvdsmeta.h.txt`). Where this doc and the header disagree, **the header wins** — file an issue, don't improvise.

## 1. Object graph

```
NvDsBatchMeta (1 per GstBuffer from muxer)
 ├─ frame_meta_list  ──► NvDsFrameMeta (1 per source frame in batch)
 │    ├─ obj_meta_list ──► NvDsObjectMeta (detections/tracks)
 │    │    ├─ classifier_meta_list ──► NvDsClassifierMeta
 │    │    │    └─ label_info_list ──► NvDsLabelInfo
 │    │    └─ obj_user_meta_list  ──► NvDsUserMeta
 │    ├─ frame_user_meta_list ──► NvDsUserMeta
 │    └─ display_meta_list  ──► NvDsDisplayMeta (OSD hints)
 └─ batch_user_meta_list ──► NvDsUserMeta
```
All lists are GSList-of-`NvDsBaseMeta*`-style nodes (exact list type per header). `NvDsBaseMeta` = common header (meta_type, copy_func, release_func, user_data, base_meta_list) — user meta nesting rides on it.

## 2. Pool & lifetime rules (the part implementers get wrong)

1. **Every meta type has a pool** owned by the batch (`NvDsMetaPool`): `nvds_acquire_*_from_pool` never fails after batch creation (pool grows); metas are **zeroed before reuse** then default-filled (parity: fork call sites assume fresh defaults). Display metas are cleared when they return to the pool rather than on acquire, for speed: their storage is already hot from text cleanup. Every in-library return path goes through the pool, so an acquired meta is still zero; a write through a pointer kept after removal is not wiped, so do not keep display meta pointers after removing them.
2. **Ownership direction:** pool → acquire → attach (`nvds_add_*`). Remove (`nvds_remove_*`) returns to pool. **Never `free()`** a pool meta; `nvds_clear_*_list` returns whole lists.
3. **Copy chains** (`nvds_copy_frame_meta` / `_obj_meta` / `_classifier_meta` / `_display_meta` / user lists): deep copies of lists; **user metas copied via their registered `copy_func`** (pyds `register_user_copyfunc` surface) — unset copy_func ⇒ shallow pointer copy with refcount implications (call-site derived; preserve exactly).
4. **Batch-level copy/release entry points** (`nvds_batch_meta_copy_func`/`_release_func`): what muxer/demuxer call when buffers are duplicated or dropped — the entire graph cascades through these; a leak here compounds per stream.
5. **`nvds_acquire_meta_lock`/`release`**: one lock per batch meta (protects cross-thread attach while app probes hold the buffer). Single-lock, not per-list — probing threads and plugin threads contend here by design; no lock ordering issues since there's exactly one.

## 3. Field semantics that consumers rely on (call-site derived)

- `NvDsObjectMeta.object_id` = tracker ID (stable across frames); `parent` for secondary-object trees; `unique_component_id` wiring for GIE filtering (ROI spec §1).
- `NvDsFrameMeta.buf_pts`/`ntp_timestamp`/`frame_number`/`source_id` populated by muxer (B3); `misc_frame_info` carries latency stats (A10's shared-memory family feeds it).
- `NvDsDisplayMeta` counts (`num_labels` etc.) are **authoritative** — OSD reads counts, not list length (A3/B6 dependency).
- `nvds_get_user_meta_type` counter semantics: component-registered types > `NVDS_USER_FRAME_META` base; v1 preserves the numeric ranges (ABI).

## 4. Verification hooks (binds to TEST-ABI-SPEC)

- Pool grow/exhaust/reuse test; zero-on-acquire test; copy-chain with registered user copy_func; release-func invocation counting; lock contention smoke (2 threads attach/detach 10k ops).
- ABI: struct layouts asserted against header (offsetof suite) — this model must sit on NVIDIA's exact memory shapes.
