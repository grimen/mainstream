# Composite contract and AMD gate (#310)

The contract comes from the frozen `includes/nvbufsurftransform.h` and
`docs/research/contracts/PORTING-MATRIX.md` (batch scatter/scale on HIP).
The initial contract test commit predates implementation and fails against the
integration baseline on an overflowing second-input rectangle. No NVIDIA binary
was inspected or linked.

## Behavior and compatibility limits

- `input_buf_count` selects filled source slots; each source rectangle is scaled
  into destination slot zero. Later inputs overwrite earlier overlapping tiles.
  Pixels outside the destination rectangles and extra destination slots survive.
- Pitch-linear RGBA, BGRA, RGBx, BGRx, RGB, BGR, GRAY8, and NV12 (BT.601/709,
  limited/full range) are supported. Matching NV12 formats scale Y and UV directly;
  color conversion respects range and matrix. RGB-to-NV12 chroma averages each
  2x2 output block. NV12 rectangles must have even coordinates and dimensions.
- Nearest/default and ignored GPU Algo4 use nearest. Bilinear interpolates all
  RGBA channels with source-crop edge replication. Algo1 uses Keys cubic
  (`a=-0.5`), Algo2 uses area supersampling, and Algo3 uses Lanczos radius 3.
  These are explicit clean-room numerical conventions, not a claim of bitwise
  equivalence to NVIDIA's unspecified kernel coefficients.
- GPU/default-with-device dispatch supports native VA imports, external public
  HIP descriptors, managed memory, pinned memory, and mixed host/device inputs.
  Host planes are staged once per call; device planes remain on the device.
  Native VA plane addresses come from the existing seam, not `dataPtr + offset`.
  HIP reports device ordinal zero for some HawkPoint external-memory pointers;
  only registered VA imports use their already-validated surface GPU binding.
- Every input's geometry, format, counts, plane extents and aliasing are validated
  before any output writes. Bad ROIs return ROI_Error; malformed metadata and
  source/destination memory overlap return Invalid_Params. Unsupported formats,
  layouts, memory types, VIC, and blending flags return Unsupported.
- HIP allocation/copy/launch/synchronization errors propagate as Execution_Error.
  They never turn into successful CPU fallback. Runtime failures may leave
  partially written output; callers must discard it. All temporary allocations
  are released after draining enqueued work. Caller device selection is restored.
- Calls finish the configured HIP stream before returning. The existing
  CompositeAsync wrapper therefore returns a completed sync object; this change
  does not claim genuine asynchronous scheduling or change that separate API.
- This ticket does not change Transform, Blend, MultiInputBlend, allocator,
  public headers, seam headers, or ABI symbols. Other pixel formats and odd NV12
  ROIs are explicitly rejected, not silently approximated.

## Reproduction

Full native configuration (mandatory hardware tests fail rather than skip):

```sh
cmake -B build -S src -DCMAKE_BUILD_TYPE=Debug \
  -DMAINSTREAM_REQUIRE_COMPOSITE_GPU_TESTS=ON
cmake --build build -j8
ctest --test-dir build --output-on-failure -R '^(composite_|nvbufsurftransform)'
sh tools/linker-oracle.sh build
python3 tools/check-link-edges.py src/ docs/audit/CLOSED-SET.md
```

`composite_amd` iterates **every visible HIP GPU**, using a nonblocking stream.
It runs analytic pixel checks on external HIP allocations and 32 actual
allocator combinations per GPU (SYSTEM/device/pinned/managed source and
output, RGBA/NV12). It verifies caller-device restoration while another GPU is
selected. `composite_amd_failures` injects every temporary allocation, async
copy, and synchronization failure, requiring Execution_Error and zero retained
temporary allocations. Invalid device IDs and foreign-device streams are also
rejected. These tests have no SKIP path.

CPU-only sanitizer gate:

```sh
cmake -B /tmp/mainstream310-cpu-asan -S tests/libs/surftransform/standalone \
  -DMAINSTREAM_TRANSFORM_ENABLE_HIP=OFF \
  -DMAINSTREAM_SURFACE_ENABLE_HIP=OFF -DMAINSTREAM_SURFACE_ENABLE_VA=OFF \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_FLAGS='-fsanitize=address,undefined -fno-omit-frame-pointer' \
  -DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'
cmake --build /tmp/mainstream310-cpu-asan -j8
ASAN_OPTIONS=detect_leaks=1 ctest --test-dir /tmp/mainstream310-cpu-asan --output-on-failure
```

For host-side ASan/UBSan around real GPU work, configure the standalone build
with HIP/VA enabled and the same sanitizer flags; run `tests/test_composite
--gpu`. The recorded ROCm run uses `ASAN_OPTIONS=detect_leaks=0`; it is **not**
a clean GPU LeakSanitizer claim. The separate CPU sanitizer gate enables leaks.

## Recorded evidence (2026-09-26)

- RX 7900 XT / Navi 31 (`gfx1100`) and Radeon 780M / HawkPoint (`gfx1103`):
  analytic external-HIP tests, 32 allocated-memory combinations per device,
  and 16 injected allocation/copy/synchronization failures per device pass.
- All six focused CTests pass with hardware enabled (no skips), including
  both mandatory GPU gates and recovery after invalid device/stream requests.
- CPU ASan/UBSan and LeakSanitizer: 2/2 pass. Both GPU matrices also pass
  host-side ASan/UBSan with leak detection disabled as described above.
- All 13 public transform exports match `abi/nvbufsurftransform.sym`.
  The repository linker oracle passes. The boundary script reports clean but
  scans zero CMake files; direct ELF dependency inspection supplements it and
  shows only open HIP/VA/DRM/EGL/GBM and system libraries.
- The native full build succeeds. The first unrestricted full CTest run had
  13 failures, all because GStreamer `mp4mux` was unavailable during unrelated
  Python sample clip generation. A local Arch GStreamer 1.28.6 isomp4 plugin
  and Matroska plugins extracted from the locally cached package into
  `/tmp/packet310-local/usr/lib/gstreamer-1.0` resolve the missing-muxer issues:

  ```sh
  GST_PLUGIN_SYSTEM_PATH=/tmp/packet310-local/usr/lib/gstreamer-1.0:/usr/lib/gstreamer-1.0 \
    ctest --test-dir build --output-on-failure -j8
  ```

  Across the full run and serial retries, 232 tests pass and 28 are skipped,
  with no remaining failures. Two analytics timing failures pass serially.
  With the cached `libgstlibav.so` also loaded, the app-config MP4 encode case
  initially aborted with an amdgpu context-loss/hard-recovery error while #308
  was running another AMD suite. After waiting for that CTest process to exit,
  `deepstream_app_config` passed alone in 9.06 seconds with the same plugin path.
  This is consistent with contention; no driver root cause is claimed. The
  earlier failure is retained here rather than being silently discarded.

  Skipped external/model/sample gates are never counted as evidence for the
  mandatory AMD composite gate. Repository-wide lint also fails on existing
  formatting outside the new files; focused clang-format and diff checks pass.
  Required cross-family review remains outstanding before merge.
