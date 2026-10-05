# Issue 466 CPU contract draft

The unmodified sample is `src/apps/reference_apps/deepstream-masktracker/`. Its config runs `deepstream-app` with a PeopleNet PGIE, `nvtracker`, mask OSD, and a finite clip. The public sample README states that tracker masks live in `NvDsObjectMeta.mask_params` with dimensions matching each object's bbox. A passing app capture therefore needs persistent tracked IDs on a moving person, a nonempty in-bbox mask on **every** tracked object, an observed SAM2 memory update, and EOS. The oracle rejects an EOS-only or detector-only trace, missing/empty/out-of-bounds masks, ID churn, static tracks, and missing memory updates. The synthetic Python capture tests the oracle; it is not app execution evidence.

The existing `tests/libs/tracker/masktracker/` tests cover low-level CPU/HIP mask association, not this app path or SAM2 memory updates. The current open backend explicitly consumes upstream masks (`segmenterType: 0`) and is not a SAM2 port; runtime completion belongs to #368. The unmodified sample config names `/opt/nvidia/deepstream/deepstream/lib/libnvds_nvmultiobjecttracker.so`. Final acceptance needs a reviewed, SHA-pinned redirect that maps that path, the tracker config, and the shipped clip to open/pinned inputs in an isolated runtime without modifying the sample config or loading closed binaries. A separate reviewed observer must capture object metadata, a real SAM2 memory-update counter, and the loaded tracker’s resolved path plus SHA-256 from the running app. The oracle compares both tracker identity fields against the pinned open library and rejects resolution of the closed NVIDIA path. Both are intentionally absent now. `run_acceptance.py` stops before any app/device launch while their hashes or shipped model/media hashes are unpinned.

`manifest.json` pins the open source/config hashes and the exact CPU oracle thresholds: at least 3 ordered frames, one ID spanning 2 frame indices with at least 1 pixel of center movement, bbox/mask dimension tolerance 1 pixel for rounding, and at least one SAM2 memory update. Shipped clip dimensions, FPS, clip/model/observer/redirect hashes remain unset. No binary or GPU was inspected or run.

CPU commands run now:

```sh
cmake -S tests/apps/issue_466 -B tests/apps/issue_466/.build-cpu -G Ninja
cmake --build tests/apps/issue_466/.build-cpu
ctest --test-dir tests/apps/issue_466/.build-cpu --output-on-failure -j1
c++ -std=c++17 -fsyntax-only -Iincludes -Isrc/libs/tracker/masktracker $(pkg-config --cflags glib-2.0 gstreamer-1.0) src/libs/tracker/masktracker/nvmot_masktracker.cpp
```

After A0 registers this local CMake directory in shared `tests/CMakeLists.txt`, #368 supplies a genuine open SAM2 backend, and the shipped clip/models plus reviewed redirect/observer are pinned, run on AMD hardware:

```sh
cmake -S src -B /home/jonas/Dev/mainstream-466-build -G Ninja
cmake --build /home/jonas/Dev/mainstream-466-build
ISSUE466_ENABLE_GPU=1 ISSUE466_CLIP=/path/to/pinned-moving-clip ISSUE466_PEOPLENET_ONNX=/path/to/pinned-peoplenet.onnx ISSUE466_SAM2_IMAGE_ONNX=/path/to/pinned-image-encoder.onnx ISSUE466_SAM2_MEMORY_ONNX=/path/to/pinned-memory.onnx ISSUE466_SAM2_DECODER_ONNX=/path/to/pinned-mask-decoder.onnx ISSUE466_TRACKER_SO=/path/to/open-sam2-tracker.so ISSUE466_TRACE_OBSERVER=/path/to/reviewed-observer ISSUE466_OPEN_REDIRECT=/path/to/reviewed-redirect ISSUE466_DEEPSTREAM_APP="$(command -v deepstream-app)" ISSUE466_TRACE_JSON=/path/to/new-issue466-trace.json ctest --test-dir /home/jonas/Dev/mainstream-466-build --output-on-failure -j1 -R '^issue466_'
ctest --test-dir /home/jonas/Dev/mainstream-466-build --output-on-failure -j1
sh tools/linker-oracle.sh /home/jonas/Dev/mainstream-466-build
python3 tools/check-link-edges.py src/ docs/audit/CLOSED-SET.md
sh tools/lint.sh lint
```

The redirect contract is `redirect observer app -c original-config trace open-tracker-so open-tracker-config pinned-clip`: it must establish private path mapping and launch the observer, which launches the unchanged app. Record its exact source/hash and prove it did not resolve the closed path. Record device identity, model/media hashes and dimensions, source caps/memory type, each object ID/bbox/mask sample and SAM2 update event, EOS, and exact command/results. Missing required inputs or wrong output are failures, not permanent skips. Keep #466 open/incomplete until final AMD evidence exists.
