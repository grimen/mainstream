# Decision: VA/HIP borrowed-surface lifetime and tiled input

**Status:** decided (A8). **Applies to:** `nvvideoconvert`
(`src/libs/gstelements/videoconvert/`), its VA import cache (`convert_vpp.c`)
and `NvBufSurface` imports. No frozen interface changes (`includes/`,
`nvbufsurface_va.h`, `provider.h`).

## Contract that any converter output must satisfy (DS parity)

DS 9.1 `nvvideoconvert` hands downstream buffers from its own output pool.
The pool size is the `output-buffers` property ("Number of Output Buffers for
the buffer pool"). Passthrough happens only when no conversion is needed
(`disable-passthrough`, "Disable passthrough mode at init time", default 0)
([DS_plugin_gst-nvvideoconvert]). Every output buffer therefore:

- **O1** carries a valid `NvBufSurface` whose pixels are complete when it is
  pushed. The synchronous API publishes only completed pixels
  (`docs/perf/converter-stream-parity.md`).
- **O2** is writable by downstream (OSD, probes). Writes never reach the
  producer's surface or any other buffer.
- **O3** supports `NvBufSurfaceMap`/`SyncForCpu`/`SyncForDevice` as the header
  describes (`includes/nvbufsurface.h:809-848`). It is exported as DMABUF
  only when `memory:DMABuf` output caps were negotiated.
- **O4** lives until downstream drops its last reference, independent of the
  input buffer and of element state (EOS, flush, READY/NULL, errors).
- **O5** is drawn from a bounded set. Too many outstanding buffers produce
  backpressure, never unbounded allocation.

## 1. Publishing the private linear import as the output (a lease)

**Allowed, as an AMD optimisation with no flag**, when the requested
conversion is the identity on the private linear copy: NV12 in and out, the
same width and height, no crop, flip or scale, and device-memory output. The
VPP copy already produced the output pixels, so a second owned allocation and
copy is waste. Because O1-O5 stay unchanged, no DS-visible behaviour changes,
and the rule for observable penalties (flag) does not apply. A lease must
meet all of the following:

- **L1 exclusive.** A leased cache entry belongs to exactly one output
  `GstBuffer`. While leased, the cache must not copy into it, hand it out on a
  cache hit, or evict it. Today the cache-hit path recopies into
  `entry->linear` without checking for outside references (`convert_vpp.c`,
  the hit loop in `gst_nv_convert_import_va_buffer_ready`). That is safe only
  because entries never leave the element. A lease implementation must make
  the hit path require `nvbuf_surface_unique_internal(entry->surface)`, and
  otherwise use another entry or the owned-output path.
- **L2 producer reuse.** The lease holds no reference to the producer
  buffer or surface. The VPP copy has completed (`vaSyncSurface` and the
  current readiness flag) before the buffer is pushed, so the decoder may
  recycle its surface at once.
- **L3 mutability.** Downstream may write the leased pixels (O2). They are a
  private copy. When the lease returns, the entry's content is stale. The
  cache is an allocation cache, never a content cache, and every use recopies
  first (already true).
- **L4 CPU map/export.** The leased `NvBufSurface` is the VA-backed import.
  CPU map must work through the import's DMABUF mapping with the header's
  sync rules (O3). If the build or driver cannot map it, the lease is not
  used, and the owned-output path runs instead.
- **L5 bound.** The number of outstanding leases is at most `output-buffers`.
  The cache capacity (`VA_CACHE_CAPACITY`, 32) also bounds them. With no free
  entry, the element takes the owned-output path, whose pool provides DS
  backpressure (O5). It never blocks waiting for a lease to return.
- **L6 lifetime.** A lease is reference-counted with its `GstBuffer`. EOS,
  flush, state changes and `gst_nv_convert_va_cache_free` must not destroy a
  leased entry. Destruction is deferred to the last unref (O4). The VA
  display reference the entry holds (`entry->display`) keeps the
  `VADisplay` valid until then.
- **L7 errors.** If the copy, sync or export fails, nothing is published from
  that entry. The frame goes to the existing VPP/host fallback, or to a flow
  error on the element's device path. No partly written lease is ever pushed.

Acceptance for the implementing packet must run on the GPU host:

```sh
MAINSTREAM_REQUIRE_AMD=1 ctest --test-dir build -j1 --output-on-failure \
  -R '^(nvvideoconvert_gpu|nvbufsurface|nvstreammux_gpu)$'
```

The packet adds tests derived from L1-L7. A downstream holds `output-buffers`
leases while the decoder recycles surfaces, and the pixels in every held
buffer stay unchanged. A downstream write does not appear in the next
frame. A map, write, unmap and read round trip on a lease works. Leases stay
valid across EOS, flush and READY→NULL. Injected copy/sync failures
(`-Wl,--wrap=vaSyncSurface`, `--wrap=vaExportSurfaceHandle`) publish nothing.
The throughput claim needs three matched 300-second B8 runs against the
current private-stream mode (`docs/perf/converter-stream-parity.md`).

## 2. Consuming the tiled decoder allocation

The decoded 1920x1088 surface uses modifier `0x0200000028a01f04` (AMD
tiled). HIP kernels in v1 address memory pitch-linearly, and running them on
a non-`LINEAR` modifier is forbidden (`docs/research/interop/DESIGN.md` 6.2
item 1). The accepted public routes, in order of preference:

1. **Linear at the source.** Negotiate linear DMABUF with the decoder through
   GStreamer's `DMA_DRM` caps (`video/x-raw(memory:DMABuf),
   format=DMA_DRM, drm-format=NV12`, implicit linear modifier)
   ([GStreamer DMA buffers]). If the decoder accepts, no copy is needed. If it
   refuses, negotiation falls back to the next route. This is the route that
   `DESIGN.md` 6.2 already prefers ("request LINEAR at alloc").
2. **Fused VA VPP.** When the whole conversion can be expressed in VPP
   (scale, CSC, crop, flip within the VPP filter set), one VPP pass writes
   the tiled input straight into the owned (or leased) output. There is no
   separate linear copy followed by a HIP pass.
3. **VPP to a private linear copy, then HIP.** This is today's path, kept for
   conversions VPP cannot express.

A HIP detile kernel for vendor tiled modifiers is out of scope for v1. It
would need a published layout for that exact modifier, with tests that match
the VPP linear copy bit for bit and that reject any other modifier. No
assumption of row-linear addressing is allowed. Fused
preprocessing (`nvdspreprocess`/nvinfer reading the tiled surface directly)
falls under the same rule.

## 3. Bounds and backpressure for pinned import entries

- The import cache holds at most `VA_CACHE_CAPACITY` (32) entries. Only
  unreferenced entries are evicted (`nvbuf_surface_unique_internal`). That
  is the current behaviour and stays.
- An entry is keyed by display, producer `VASurfaceID`, GPU, width and
  height. A recycled producer surface reuses its entry, and the content is
  always recopied. A renegotiated size makes a new key.
- When the cache is full of referenced entries, the element must not
  allocate a fresh linear VA surface per frame. That churn is the failure
  mode behind the 32-bit arena exhaustion
  (`DECISION-N16-B16-ACTIVE-SET.md`). It uses the owned-output path, and its
  pool applies backpressure. Today entries are referenced only during a
  serialized conversion, so the cache cannot be full of referenced entries.
  Leases (section 1) make it possible, so the lease packet must add this
  fallback and its test.
- Allocation, export or sync failure: no publish, same as L7.

## What remains for the maintainer

Nothing here needs a maintainer decision. The lease itself still has to be
implemented and measured in a follow-up perf packet, against L1-L7 and the
GPU acceptance above. This record proposes no runtime change and changes no
code. The current code meets O1-O5 because entries never leave the element.

[DS_plugin_gst-nvvideoconvert]: https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_plugin_gst-nvvideoconvert.html
[GStreamer DMA buffers]: https://gstreamer.freedesktop.org/documentation/additional/design/dmabuf.html
