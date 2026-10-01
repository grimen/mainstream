# Analytic ReID fixture

`tiny_reid.onnx` is the original repository fixture from #196 (commit
`2e0824c4`), not a trained model or NVIDIA artifact. It reduces each input
RGB channel over its spatial axes: float32 `[1,3,32,16]` named `input` to
float32 `[1,3]` named `output`. It has no learned weights. The tracker
normalizes those three channel means into a feature vector.

The CPU test checks ONNX validity and evaluates the model with ONNX's NumPy
reference evaluator. Unequal channels and a two-half spatial pattern have
an independently specified mean; pure red and blue crops produce orthogonal
vectors. This catches dimension/channel mistakes without loading a provider
or touching a device. It is not evidence of real-world ReID accuracy or of
MIGraphX compilation, execution, tracking IDs, or GPU validation.

Run the isolated CPU-only gate with CMake and Ninja:

```sh
cmake -S tests/libs/tracker/deepsort -B /tmp/deepsort-fixture-cpu -G Ninja
cmake --build /tmp/deepsort-fixture-cpu
ctest --test-dir /tmp/deepsort-fixture-cpu --output-on-failure -j1
```

Python, NumPy and ONNX are needed for this check. Missing NumPy/ONNX yields
an explicit CTest skip, never a validation pass. The existing opt-in tracker
test still requires actual MIGraphX execution and remains deferred while
devices are reserved.

`deepsort_crop_cpu` separately checks CPU crop bounds without linking any runtime
provider: finite extreme boxes, full-surface spanning boxes, fractional outward
rounding, empty/outside/nonfinite rectangles, and dimensions beyond the helper's
integer coordinate range. Clamping uses double before integer conversion; the
histogram area decision uses a wide integer product. UBSAN and float-cast-overflow
checks exercise these edge cases. This tests bounds only, not device memory.

`deepsort_pixels_cpu` covers declared whole-plane extents, truncated/unknown
allocations, short stride, RGB/BGR default stride, nonzero plane offsets, NV12
chroma extents and separately mapped host planes. Unsupported or unreadable
layouts return false; CHW extraction propagates that failure rather than
fabricating a black input for inference. Caller-provided pointers must already
be host-readable and allocation metadata must be truthful; these functions do
not map, synchronize, or validate device pointers.

For the complete tracker CPU fixture plus these helpers, use the dedicated
CMake 3.28+ project (GCC/Clang with GNU-compatible linker):

```sh
cmake -S tests/libs/tracker/deepsort/cpu-only -B /tmp/deepsort-host -G Ninja
cmake --build /tmp/deepsort-host
ctest --test-dir /tmp/deepsort-host --output-on-failure -j1
```

That project compiles the real provider dependency for linking but wraps
`provider_create` in the tracker test with a fatal guard, and CTest explicitly
disables the existing MIGraphX opt-in. The shared-object check only inspects
NvMOT symbol presence. No provider implementation is substituted or validated.
This is a CPU tracking/crop gate, not the full repository or GPU gate.
