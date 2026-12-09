# Can orientation CPU-side draft

This packet compiles the unchanged `deepstream-can-orientation-app` and adds a read-only probe after its own `processedBufferProbe`. The observer writes one event per frame with the numeric result metadata and display labels. `check_capture.py` requires every predeclared angle to be finite, within 5° modulo 180, displayed as the same `yaw` value, and followed by EOS. Six oracle tests prove that EOS-only output, missing display metadata, non-finite/wrong angles, and mismatched display text fail. The JSON transcript is a test of the oracle, not evidence of app execution.

`can_axes.grey` is a deterministic **clean-room proxy**, 64×64 GREY, three frames at 0°/45°/90°, seed 456. Its hash and dimensions are in `manifest.json`. `test_axis.c` uses independently predeclared 0°/45°/90° values to test the pure-C principal-axis estimator. The packet-owned C callback library reads mapped NV12 luma, computes the dark foreground axis, and attaches `NVDS_GST_CUSTOM_META + 100`, the metadata type the unmodified app reads. It fails if a surface cannot be mapped or no finite orientation exists. It does not imitate VPI internals.

`can_axes.grey` is the acceptance input. Its angles (0°, 45°, 90°), 5° tolerance, and `raw_sha256` were fixed before any GPU run. `run_acceptance.py` checks that hash, rewrites a temporary copy of the sample yaml to those dimensions plus the open custom library, and launches the unmodified binary. It does not skip, and it does not read a shipped NVIDIA can archive. The CPU compile stub still aborts and is not the AMD binary. With `-DCAN_ORIENTATION_ENABLE_AMD=ON` the sample links a HIP `cudaGetDevice` implementation and `can_orientation_acceptance` is registered with no `SKIP_REGULAR_EXPRESSION`.

The directory is registered from `tests/CMakeLists.txt`. CPU configures still build `can_orientation_axis_contract` and `can_orientation_capture_contract`. They do not register `can_orientation_acceptance`, so a missing opt-in cannot pass as a skip.

```sh
cmake -S src -B build/host -G Ninja -DCAN_ORIENTATION_ENABLE_AMD=ON
cmake --build build/host --target can_orientation_sample can_orientation_can_axis_customlib gstnvdsvideotemplate gstnvvideoconvert gstnvmultistream
HIP_VISIBLE_DEVICES=0 ctest --test-dir build/host -R '^can_orientation_acceptance$' --output-on-failure -j1
```
