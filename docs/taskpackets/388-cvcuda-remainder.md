# Packet #388 — CV-CUDA Python remainder

**Issue:** [#388](https://github.com/grimen/mainstream/issues/388) · **Parent:** #180 · **Refs:** #55
**Base:** `integration/v0.1` · **Implementation branch:** `packet/388` · **Effort:** L
**Target:** PARITY §12, `import cvcuda`, partial → full for the declared portable subset.

## Ownership and clean-room inputs

Own `src/bindings/cvcuda/`, `src/bindings/nvcv/`, `src/libs/cvcuda/`, `tests/bindings/test_cvcuda.py` and `tests/libs/cvcuda/`. Follow CODEOWNERS for review; changes outside these paths need a separate packet. The shipped Apache-2.0 wrapper already exposes `Tensor`, `as_tensor`, backend selection, resize, color conversion, normalize, crop, convert, Gaussian, composite and affine warp. Use public CV-CUDA operator documentation and the declared Python signatures as the independent contract; no proprietary wheel or CUDA binary may be consulted.

## Contract to finish

1. Publish a finite operator/type/layout matrix for the portable subset in the implementation PR. For each declared operation, Python and C entry points must agree on shape, dtype, layout, numerical result and error behavior. Preserve `import cvcuda` and the `nvcv.Tensor` alias; do not claim unsupported CV-CUDA operators as implemented.
2. CPU baseline covers nearest/linear resize, RGB↔gray/color conversion, normalization including scale-as-stddev, crop clipping, dtype conversion, Gaussian, composite and affine warp with independently calculated tiny-image expected results. Invalid shape, channels, dtype, rectangle and transform must fail deterministically without buffer overrun.
3. HIP backend executes the same supported matrix on the AMD device and returns equivalent host-visible results within operator-specific numerical tolerances. Backend selection and device transfer must be observable. An unavailable HIP backend must not be presented as a successful HIP result or silently satisfy the opt-in gate.
4. The word “full” applies only after the public operator census and the project’s v1 scope are reconciled. Any public operator excluded from v1 is listed explicitly with a follow-up issue or architect decision; a passing subset alone cannot silently close this remainder issue.

## Verification gate

Write tests first from public signatures and independently computed reference pixels, not mirrored from the current implementation. Run the Python and C CPU CTests plus local linker-oracle and boundary-guard gates. Include at least one multi-pixel nonuniform fixture per operator to distinguish wrong channel, interpolation, layout and crop semantics from a constant-image false pass.

Add an opt-in HIP CTest that requests the device, proves HIP work ran, and compares CPU/HIP output with documented tolerances; it fails if requested prerequisites are absent. Defer AMD execution until #448 releases the device. Record the operator matrix, exact gates and residual exclusions in the implementation PR; keep `incomplete` until the AMD and scope gates pass.

## Done / forbidden

Done after the scoped census, CPU/HIP gates and independent review pass. Implementation PR uses `Closes #388` and `Refs #55`. Do not edit `includes/`, either seam header or upstream NVIDIA files without an in-file notice plus `patches/` entry. Do not use EULA binaries or link from `docs/audit/CLOSED-SET.md`.

## Operators recorded by packet/388-amd

CPU and HIP, HWC U8. Census: `src/libs/cvcuda/OPERATOR_CENSUS.md`. This list does not relax the rules above.

- `flip` — flipCode 0 vertical, >0 horizontal, <0 both. Channels 1..4.
- `rotate90` — k = 1, 2, 3 counterclockwise. k = 1 and k = 3 swap H/W. Not public `rotate`.
- `threshold` — binary `dst = src > thresh ? maxval : 0`. Not per-batch thresh or BINARY_INV.
- `erode`, `dilate` — 3×3 rectangle, channels 1 or 3, replicate border. Not public `morphology`.
- `pad` — constant border value on every channel. Not public `copymakeborder`.

Public CV-CUDA 0.18 names outside the pre-existing eight operators plus this subset stay excluded.
