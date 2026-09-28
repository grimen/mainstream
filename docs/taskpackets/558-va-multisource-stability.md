# Packet 558 — VA multi-source stability

Issue: https://github.com/grimen/mainstream/issues/558

## Contract

The four-source `test3_multiuri_urisrcbin_4` graph must decode H.264 with VA hardware and complete without memory faults on both AMD render devices. Keep the explicit CPU NVMM alias path functional. Diagnose buffer lifetime, mapping, negotiation, synchronization, and downstream interactions from open source and runtime instrumentation only.

## Ownership

- `src/libs/gstelements/v4l2dec/`
- `src/libs/gstelements/urisrcbin/`
- `src/libs/gstelements/videoconvert/`
- `tests/apps/test3_multiuri/`
- This packet brief

Do not modify NVIDIA-derived files, frozen headers, or closed-set inputs.

## Verification gate

1. Add a regression based on the multi-source app contract before changing runtime behavior.
2. Demonstrate VA hardware decode on renderD128 and renderD129 with at least 50 serial repeats of the four-source graph per device.
3. Run the complete local CTest suite with zero failures and local lint, linker oracle, and boundary guard.
4. Do not count a CPU-only alias or software decoder run as hardware acceptance.
