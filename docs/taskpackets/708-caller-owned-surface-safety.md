# Packet 708 — caller-owned surface safety

Issue #708, blocker for #448. Branch packet/708 from integration/v0.1.

Contract: the unchanged appsrc sample allocates only the public NvBufSurface and surfaceList, with external HIP dataPtr. Never read an allocator-private tail from such an object. Private allocation mapping/refcount/destruction operations must reject foreign surfaces safely, without freeing caller storage. Consumers may use a validated external device dataPtr through their existing path. Runtime-owned surfaces must keep working across independently linked runtime copies; a process-local registry alone is insufficient. No public signature/layout changes.

Ownership: src/libs/surface/nvbufsurface.c, nvbufsurface_priv.h, nvbufsurface_egl.c; tests/libs/surface/ and this packet. No includes/, frozen VA/provider seam, upstream app, or IPC owner work. Do not change other consumers; report any independent consumer defect separately.

Test first: a guard-page public-only object must safely reject private maps and destruction; a runtime allocation created by a separate shared-library copy must map and release through the other copy. Add explicit AMD checks for caller-owned device memory lifetime. Reproduce the #448 failure before, then replay the unchanged app against the fixed runtime. Run focused CPU/sanitizer/AMD tests, full serial CTest, linker oracle, lint/boundary, and independent cross-family exact-head review before merging.
