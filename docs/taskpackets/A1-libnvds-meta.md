# Packet A1 — `libnvds_meta` Clean-Room Reimplementation

**Model:** GLM · **Wave:** 1 (day 1) · **Blocked by:** — · **Unblocks:** A9, A10

## Objective
Implement `libnvds_meta` from the frozen public header — the NvDsBatchMeta/FrameMeta/ObjectMeta pool-and-list engine linked by ~79 fork components. CLEANROOM.md Tier-1 #1.

## Inputs (read-only — the contract)
- `includes/nvdsmeta.h` (frozen; do not modify, do not fork it)
- `docs/research/contracts/api-nvdsmeta.h.txt` (inventory: 63 functions, 12 structs)
- Call sites across the fork (Apache-2.0 — permitted evidence for semantics/signatures)
- `docs/deliverables/CLEANROOM.md` #1 notes

## Ownership
- `src/libs/nvds_meta/**` and `tests/libs/nvds_meta/**` — nothing else.

## Contract highlights (verify against header, not this packet)
- Pool-based allocators: batch/frame/object/classifier/label/display/user meta; `nvds_acquire_*_from_pool` / `nvds_add_*_to_*` / `nvds_get_*` / `nvds_copy_*` / `nvds_release_*_to_pool` families.
- User-meta copy/notify chains (`NvDsUserMeta` copy_func/release_func/user_data).
- Meta locks (`nvds_acquire_meta_lock`/`release`), past-frame meta structures.
- glib conventions (GSList/GList where the header dictates); sizeof/layout must match the header exactly — ABI is the product.

## Method
1. **Write conformance tests from the header first** (pool exhaustion, add/remove ordering, copy/release chains, lock reentrancy). Tests assert against the header's struct layouts (`sizeof`, offsets of key fields).
2. Implement free-list pools with the semantics evident from fork call sites (single-threaded-per-batch assumptions; locks guard cross-thread access points only).
3. Derive any function not declared in the header only from call sites; record each in `src/libs/nvds_meta/HIDDEN-API.md`.

## Verification gate (CI)
Unit + conformance tests green; **linker-oracle**: link forked `gst-nvdsmetautils` plugin (lightest consumer) against your lib — undefined `nvds_*` symbols must be empty or listed in HIDDEN-API.md as out-of-lib.

## Done means
A9 and A10 can start (they link your lib); forked metadata consumers compile+link.

## Forbidden
Modifying any NVIDIA header; changing struct layouts "for cleanliness"; implementing gst-buffer attach APIs (that's A9); reading/deriving anything from EULA binaries.
