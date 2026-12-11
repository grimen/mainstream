# Decision: N16/B16 mux active set and the GPU 32-bit arena

**Status:** decided (A8). **Applies to:** `nvstreammux`, `nvvideoconvert`,
`NvBufSurface` allocation, and the nvinfer/MIGraphX batch path.
**Question:** how should full N16 with mux `batch-size=16` be supported,
given that the VA-backed path exhausted Mesa's 32-bit GPU address arena? The
options were a different output memory path, a hard active-set limit, or
declaring B16 out of scope.

## Decision

1. **Full B16 is in scope, and the mux never lowers `batch-size`.**
   The DS 9.1 nvstreammux docs define `batch-size` as "Maximum number of
   frames in a batch" (Integer, 0 to 4,294,967,295) and say "The muxer forms
   a batched buffer of batch-size frames". A batch goes out early only when
   `batched-push-timeout` expires ("to push the batch even if a complete
   batch is not formed") ([DS_plugin_gst-nvstreammux]). Any change that caps
   the batch below the configured value would change `NvDsBatchMeta`
   (`max_frames_in_batch`, `num_frames_in_batch`) and the batch grouping seen
   by downstream elements and probes. That includes the "capacity four for
   requested batches above eight" fallback considered in packet 976. Such a
   cap is rejected, not only placed behind a flag.
   Guard: `test_sixteen_sources_fill_one_batch_of_sixteen` in
   `tests/libs/gstelements/mux/test_nvstreammux_batching.c`.

2. **Fix the memory path, not the batch.** Packet 976 (`a0efc758`, #979)
   identified the growing resource. VA-backed external HIP mappings for
   element-owned converter outputs exhausted Mesa's 32-bit address space
   through allocation and mapping churn
   (`docs/taskpackets/976-n16-resources.md`, Result). The rule is now:
   - An element-owned surface that is not exported as DMABUF is a contiguous
     device-local HIP allocation (`isContiguous`, `NVBUF_MEM_CUDA_DEVICE`).
     CPU mapping goes through bounded per-plane host shadows.
     `gstnvvideoconvert.c` sets `p.isContiguous = !self->out_dmabuf_caps`,
     and the mux sets `p.isContiguous` for device-only batches
     (`gstnvstreammux.c`, `form_batch`).
   - VA-backed allocation, with its external HIP mapping, is used only where
     a VA or DMABUF consumer needs it: negotiated `memory:DMABuf` output,
     VA VPP/encode input, and decoder import. Those imports are cached once
     per surface (`docs/research/interop/DESIGN.md` 6.2 item 3) and live
     inside bounded pools.
   - Pools stay bounded by the DS properties (`nvstreammux`
     `buffer-pool-size`, "Number of buffers in output buffer pool";
     `nvvideoconvert` `output-buffers`), plus the converter VA cache capacity
     (32 entries, `convert_vpp.c`). No hidden active-set limit is added on top.

3. **AMD performance.** Nothing here changes DS-visible behaviour, so no
   `MAINSTREAM_*` flag is needed. The contiguous device path is the faster
   path: it removes per-frame VA import churn. Any later B16 throughput work,
   such as the remaining gap between the B16 and B4 per-source rates, must
   keep batch size and memory semantics, and goes through normal perf
   packets.

## Evidence and verification

- Packet 976 `run42` on the RX 7900 XT ran 300 s of N16 with full mux B16.
  All 16 sources progressed at 7.033 FPS/source (112.533 aggregate), with
  zero Mesa errors and clean teardown. Live surfaces peaked at 450 over
  18,300 creates, so the churn stayed inside a bounded pool.
- CPU guard: the 16-source, batch-size-16 contract test passes on `main`.
  It fails when the rejected cap (`batch_size > 8 -> 4`) is injected into
  `video_batch_size()`. That is mutation red evidence.

Re-verify on the GPU host (not run here, because the GPU was busy):

```sh
cmake -B build-rel -S src -DCMAKE_BUILD_TYPE=Release && cmake --build build-rel
MAINSTREAM_REQUIRE_AMD=1 ctest --test-dir build-rel -j1 --output-on-failure \
  -R '^(nvbufsurface|nvvideoconvert_gpu|nvstreammux_batching|nvstreammux_gpu|nvinfer_migraphx_device)$'
python3 tests/perf/ds_parity/generate_configs.py amd RUN_ROOT
MAINSTREAM_DEBUG_SURFACE_LIVE=1 python3 tests/perf/ds_parity/run_benchmark.py --runtime amd \
  --root RUN_ROOT --repo . --app build-rel/apps/mainstream-app/deepstream-app \
  --cells n16_b16_tracker0 --seconds 300
grep -ci 'mesa\|amdgpu.*fail' RUN_ROOT/amd/n16_b16_tracker0/run*.log   # expect 0
```

Pass when all three runs reach 300 PERF rows with 16 progressing sources and
zero Mesa allocation errors, and when `SURFACE_LIVE count` stays flat after
warm-up.

## Decided: startup batches wait for batch-size or the timeout

With no mux config file, mainstream used to emit a batch once each pad that
had delivered a buffer had a frame queued, even below `batch-size`
(`video_ready`, `ded1ac16`, `patches/parallel-infer.patch`). That was added
for the parallel-inference app. DS waits: "The muxer pushes the batch
downstream when the batch is filled or the batch formation timeout
batched-push-timeout is reached" ([DS_plugin_gst-nvstreammux]). The
maintainer chose DS behaviour, and the mux now waits the same way.

The parallel app needed the early emit because the batch was formed
first-in, first-out. A source that ran ahead could fill a batch on its own,
and the branch muxes behind `nvstreamdemux` then waited a full
`batched-push-timeout` for the sources missing from it. The mux now
collects the batch round-robin, at most ceil(`batch-size` / video sink pads
not at EOS) frames from each source. DS: "It tries to collect an average of
(batch-size/num-source) frames per batch from each source". With the
parallel app's batch-size equal to its source count, that is one frame per
source, so no source fills a batch alone.

On a CPU copy of the parallel app's mux topology, without inference, both
versions reach EOS (four sources, three branch muxes, `nvdsmetamux`, 1200
frames). Waiting for `batch-size` without the per-source cap took 1.5 to 6.8
s against 0.5 s before. With the cap it takes 0.36 to 0.58 s. The app itself
runs only on the GPU host (`parallel_inference_amd_acceptance`).

Guards in `tests/libs/gstelements/mux/test_nvstreammux_batching.c`:
`test_sixteen_sources_fill_one_batch_of_sixteen` (no batch before the
sixteenth frame), `test_round_robin_fills_batch_from_fewer_sources` and
`test_source_ahead_does_not_fill_the_batch`.

[DS_plugin_gst-nvstreammux]: https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_plugin_gst-nvstreammux.html
