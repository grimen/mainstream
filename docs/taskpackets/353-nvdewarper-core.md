# Packet 353 — nvdewarper core geometry

**Issue:** https://github.com/grimen/mainstream/issues/353
**Parent epic:** #173
**Base/branch:** `integration/v0.1` → `packet/353`
**PARITY row:** `nvdewarper` core (HIP remap + CPU bilinear)

## Contract

Call the shipped `nvdewarper` element (and `gst_nv_dewarper_cfg_parse`). Do not reimplement the projection inside the test. An independent oracle may use the public `NvDsSurfaceType` source/destination names and the standard pinhole, equidistant-fisheye, equirectangular, and cylindrical cameras.

Locked fixture: 64×48 RGBA, `fx = fy = 16`, principal point `(31.5, 23.5)`, zero rotation and distortion, `control = 1`. The sample location is the integer destination pixel.

- Perspective (`projection-type=3`) keeps a landmark within 0.75 px.
- Fisheye, pushbroom, vertical cylinder, equirectangular, and horizontal cylindrical each move that landmark by at least 3 px versus identity. A passthrough copy is a failure.
- CPU and HIP outputs agree within 3 code values per RGBA channel.
- Projection ids outside `1..18`, a non-numeric projection, a missing projection, a missing `[property]` group, or a file that is not a key file return an error. They must not emit a perspective image. Unknown *keys* still warn and continue (#184).
- HIP runs on device 0. `SKIP` only when HIP is absent. On the RX 7900 XT the test prints `geometry changed:` with the source landmark and the output pixel.

## Ownership

- `src/libs/gstelements/dewarper/**`
- `tests/libs/gstelements/dewarper/**`
- this packet
- the `nvdewarper` core row in `docs/PARITY.md`

Do not edit `includes/`, frozen seam headers, or the dewarper sample app (#450).

## Verification

`cmake -B build -S src && cmake --build build --target test_nvdewarper test_nvdewarper_geometry test_nvdewarper_gpu`

Then `ctest` those three tests. The GPU binary runs twice under `HIP_VISIBLE_DEVICES=0` with `flock` on the shared GPU lock. Both logs must show a non-identity landmark move.

## Forbidden

No EULA binaries, no `docs/audit/CLOSED-SET.md` inputs, no mirror test that calls `dewarp_map_src`, no silent perspective fallback for a rejected config.
