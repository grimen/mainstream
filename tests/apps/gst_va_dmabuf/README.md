# Issue #305: device-resident batches

The `gst_va_dmabuf_resident*` tests cover the remaining native surface path in
#305. Two distinct NV12 VA/DMABUF sources feed mux → convert → real MIGraphX
inference. Four batches each contain both sources. Input GstBuffers have no host
pixel storage. The mux may use linear HIP output, as selected by the existing
#542 implementation; device residency does not require every intermediate to
have a DMA-BUF descriptor.

Assertions check actual DMA-BUF descriptors on inputs, each output slot's HIP
pointer and pixels, both frame metadata records, and source-specific model
results. Linker wrappers count host surface maps, host GstVideoFrame maps and
host preprocessing. Existing transfer counters check the mux, converter and
inference input tensor. Fixture uploads and assertion downloads are outside the
streaming no-staging requirement. NV12 and RGBA are nvinfer's advertised formats.
The third case forces conversion when matching caps permit in-place GstBuffers.

These are explicit hardware gates: absent HIP, VA, or working MIGraphX is a
failure. They have no CTest SKIP rule. CPU-only builds do not build these targets.

```sh
cmake -B build -S src -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_HIP_COMPILER=/opt/rocm/llvm/bin/clang++ \
  -DCMAKE_HIP_ARCHITECTURES='gfx1100;gfx1103' -DCMAKE_PREFIX_PATH=/opt/rocm
cmake --build build -j 4
HIP_VISIBLE_DEVICES=0 ctest --test-dir build --output-on-failure -R '^gst_va_dmabuf_resident'
HIP_VISIBLE_DEVICES=1 ctest --test-dir build --output-on-failure -R '^gst_va_dmabuf_resident'
```

## Local evidence (2026-09-26)

Base: integration/v0.1 `16abd3b`. Before implementation, the original single-batch
regression failed eight assertions: the converter lost the second slot, inference
used slot zero, two host surface maps and one host video-frame map occurred, and
both preprocessing calls staged host input. The RGBA case subsequently failed
without device RGBA preprocessing.

After the fix, all three repeated-batch cases pass on the RX 7900 XT (Navi 31,
logical GPU 0) and Radeon 780M (HawkPoint, logical GPU 1). Each reports four
batches, eight inferred frames, zero surface maps, zero video-frame maps, and
zero host preprocessing. No skip is counted as a hardware pass.

The same six cases pass with C/C++ AddressSanitizer and UndefinedBehaviorSanitizer.
The HIP kernels themselves are not sanitizer-instrumented. This machine needs
`LD_LIBRARY_PATH=/opt/rocm/lib/migraphx/lib:/opt/rocm/lib` for MIGraphX plugins in
that build and `ASAN_OPTIONS=detect_leaks=0:use_sigaltstack=0`. With the default
alternate signal stack, GCC ASan fails during thread teardown with
`failed to deallocate ... unable to unmmap`; that run is not a pass. GPU leak
checking is excluded. Host nvinfer and converter tests pass ASan/UBSan with leak
checking enabled and `HIP_VISIBLE_DEVICES=-1`, outside sandbox ptrace.

Full project build, header-derived linker oracle, changed-file clang-format and
`git diff --check` pass. The boundary guard reports zero violations but scans zero
CMake files; direct `readelf -d` checks of mux, converter and inference modules
show only open GStreamer/GLib, HIP, VA/DRM/EGL/GBM and system dependencies.
Repository lint still reports pre-existing files covered by the separate #556
cleanup; this patch does not restyle them.

The final combined local CTest accounting is **215 passed, 44 skipped, zero
failures** across all 259 tests. The original gate completed in two segments
after an interruption and had 13 Service Maker fixture failures from missing
`mp4mux`. Supplying the cached GStreamer 1.28.6 LGPL plugin at
`/tmp/packet310-local/usr/lib/gstreamer-1.0/libgstisomp4.so` cleared those failures:
12 passed and `pyservicemaker_sample_pipeline_kafka` skipped because
`kafka-python` is unavailable. The three smart-recording cases produced playable
MP4 files and reached EOS. This is the original full scan plus a targeted rerun
of its 13 failures, not a new whole-suite run under the cache environment.

The cache was verified with `gst-inspect-1.0 mp4mux`. CTest sets
`GST_PLUGIN_PATH` for these tests, so the versioned environment variable supplies
both the cache and this worktree's plugins:

```sh
GST_PLUGIN_PATH_1_0="/tmp/packet310-local/usr/lib/gstreamer-1.0:$PWD/build/gst-plugins" \
GST_REGISTRY=/tmp/305-plugin-cache-registry.bin HIP_VISIBLE_DEVICES=0 \
  ctest --test-dir build --rerun-failed --output-on-failure -j 1
```

All mux, converter, nvinfer and new resident-path CTests passed. Skipped external,
model and sample dependencies are not hardware acceptance evidence.

## Imported-buffer gate pending hardware validation

The imported fixture uses `NvBufSurfaceGetMapParams` / `NvBufSurfaceImport` to
create an independent VA/DMABUF source before enqueueing. It has no host pixel
shadow. The old mux fallback read that empty `GstBuffer`, producing 20 host
GstVideoFrame maps, four host surface maps, and incorrect pixels and model
results across four batches. The mux now composes imports with no host storage
via HIP and fails the batch if their device-only composition fails.

The NV12, RGBA and in-place imported cases are registered as explicit CTests.
Run all six resident cases on each render node:

```sh
HIP_VISIBLE_DEVICES=0 ctest --test-dir build --output-on-failure -R '^gst_va_dmabuf_resident'
HIP_VISIBLE_DEVICES=1 ctest --test-dir build --output-on-failure -R '^gst_va_dmabuf_resident'
```

These imported cases have only been compiled so far. The AMD hardware runs
must confirm pixels, model results, zero host maps and stable repeated use
before #305 can be marked done/full. Integration #542's imported decoder
mitigation remains; #559 and #545 own decoder lifetime and file-loop validation.

## Model provenance

`resident_model.h` embeds a generated, parameter-free ONNX Identity graph. It is
not a downloaded or proprietary model. Its float `[1,3,8,8]` input is named
`images` and its output is `out`; ONNX opset is 13 and IR version is 8. Recreate
its bytes with the open ONNX Python package:

```python
from onnx import TensorProto, checker, helper
model = helper.make_model(
    helper.make_graph(
        [helper.make_node("Identity", ["images"], ["out"])],
        "resident contract fixture",
        [helper.make_tensor_value_info("images", TensorProto.FLOAT, [1, 3, 8, 8])],
        [helper.make_tensor_value_info("out", TensorProto.FLOAT, [1, 3, 8, 8])],
    ),
    opset_imports=[helper.make_opsetid("", 13)],
    ir_version=8,
)
checker.check_model(model)
print(", ".join(f"0x{b:02x}" for b in model.SerializeToString()))
```
