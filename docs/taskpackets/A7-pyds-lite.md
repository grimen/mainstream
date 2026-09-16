# Packet A7 — pyds-lite Bindings Skeleton

**Model:** Claude (preferred) or GLM · **Wave:** 1 · **Blocked by:** —

## Objective
Python bindings for the hot pyds API surface (census in `docs/research/contracts/README.md` §A6), developed against stub shared libs built from the frozen headers now, switching to A1/A9's real libs when they land.

## Inputs (read-only)
- Reference bindings: `refs/deepstream_python_apps/bindings/src/bind*.cpp` (13 modules — study ergonomics, do not copy wholesale)
- Frozen headers: `includes/nvdsmeta.h`, `gstnvdsmeta.h`, `nvbufsurface.h`, `nvdstracker.h`
- Usage census (§A6): `gst_buffer_get_nvds_batch_meta`, frame/object/classifier/display/user meta traversal, `get_nvds_buf_surface(_gpu)`/`unmap` (GPU-frame path), meta locks, `get_string`, segmentation masks

## Ownership
- `src/bindings/pyds_lite/**`, `tests/bindings/**`, stub libs under `tests/bindings/stubs/`

## Contract
- `pyds_lite` package: same call patterns as pyds for the census functions (users port by changing the import); return types where pyds returns dict-like views must behave equivalently.
- GPU-frame path: `get_nvds_buf_surface(_gpu)` returns objects exposing `__cuda_array_interface__` (CuPy-interopable) over mapped memory; `unmap` releases. Design the mapping so the underlying call is our NvBufSurface map (stub now, real in B-wave).
- C extensions via pybind11 (or Cython if closer to pyds object semantics — justify choice in RFC note).

## Method
1. Build stub .so from frozen headers (empty impls) — this is what tests run against this wave; **contract assertions live in the tests, not the stubs**.
2. Meta-object traversal API: batch→frame→object→classifier/label iteration matching pyds shapes; zero-copy views over C structs.
3. Property/introspection parity spot-tests against pyds documented behavior.

## Verification gate (CI)
Import + traversal roundtrip tests green against stubs; `__cuda_array_interface__` shape/dtype/typestr correctness verified with NumPy-backed fake memory; no C-lib symbol drift (tests fail if stub exports change vs headers).

## Done means
When A1/A9 land, swapping stubs→real libs is a link change; deepstream-test1-style scripts run unchanged modulo import.

## Forbidden
Binding APIs outside the census without an issue to A8; copying NVIDIA binding code beyond Apache-2.0 terms (attributed adaptation is fine — record provenance); modifying headers.
