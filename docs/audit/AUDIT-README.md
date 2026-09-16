# Phase 0 EULA Boundary Audit — Results

**Date:** 2026-09-16 · **Subject:** NVIDIA/DeepStream v9.1.0 monorepo + official release debs
**Parent plan:** `~/.opencode/plan/deepstream-rocm-clone-plan.md` · **Method:** `~/.opencode/plan/phase0-eula-boundary-audit.md`

## Verdict

**Fork-and-transplant fully viable. Hybrid fallback NOT triggered.** The v1-relevant closed set is small (14 libs + 3 element families), precisely bounded, and fully specified by open Apache-2.0 headers. Total *net-new* clean-room work ≈ **15–25 person-weeks** (Tier 1 + Tier 3 in CLEANROOM.md); the remainder of the closed set is exactly the AMD backend transplantation already planned, now with a precise API contract.

Headline findings:

1. **95.4% of source files** (1312/1376) carry Apache-2.0 SPDX headers; it is the *only* license identifier in the tree
2. **The muxer is open** — `gst-nvmultistream2` provides the classic `nvstreammux` element name in DS 9.1 (the closed `nvdsgst_multistream_legacy.a` is superseded)
3. **The inference seam is open** — `nvdsinfer_backend.cpp` (the TensorRT call site) is Apache-2.0 source; MIGraphX provider slots in-tree
4. **The OSD CUDA renderer is open** (`cuosd.cpp`) — HIP-translatable
5. **The whole message stack is open**, including Kafka/AMQP/Azure/MQTT/Redis adaptors and YOLO custom parsers
6. **Closed and unavoidable:** the metadata pair (`libnvds_meta` 55 KB / `libnvdsgst_meta` 33 KB), gst helper (39 KB), NvBufSurface family (the 16 MB `nvbufsurftransform` is the giant — replaced by VA VPP + HIP kernels by design), `nvvideoconvert`/`nvv4l2*` element contracts, tracker lib (replaced by open NvMOT trackers)

## Layout

```
deepstream-audit/
├── repo/DeepStream/          # shallow clone @ v9.1.0 (174 MB, LFS skipped)
├── evidence/                 # debs (listed only, quarantined) + manifests + lib inventories
│   ├── deepstream-binaries-x86_9.1.1_amd64.deb   (SHA-256 in CLOSED-SET.md)
│   ├── deepstream-9.1_9.1.1-1_amd64.deb
│   ├── closed-set-full-manifest.txt              (binaries-deb listing, 65 files)
│   ├── full-sdk-manifest.txt                     (SDK-deb listing, 2974 files)
│   ├── full-sdk-libs.txt / open-built-libs.txt   (three-way diff inputs)
│   └── deb/, sdk/                                (extracted control/data tars)
└── deliverables/
    ├── BOUNDARY.md           # GREEN/YELLOW/RED/OUT classification w/ evidence
    ├── CLOSED-SET.md         # verbatim closed manifest + hashes + sizes
    └── CLEANROOM.md          # sized reimplementation list (tiers, protocol)
```

## Residual items (require CUDA-host baseline build — next Phase 0 step)

- [ ] Negative-build test (repo without binaries debs) — empirically validates the boundary
- [ ] `ldd` reference build — catch statically-hidden edges
- [ ] Confirm two suspected diff false-positives (`libgstnvcustomhelper.so`, `libnvds_service_maker.so`)
- [ ] Legal handoff: CLOSED-SET.md + license scan + fork NOTICE/attribution text
