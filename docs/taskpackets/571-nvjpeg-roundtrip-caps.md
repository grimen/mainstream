# Packet 571 — nvjpeg default roundtrip caps

Issue: https://github.com/grimen/mainstream/issues/571

## Ownership

- `src/libs/gstelements/nvimage/gstnvjpeg.c`
- `tests/libs/gstelements/nvimage/test_nvjpeg.c`
- `tests/libs/gstelements/nvimage/test_nvjpeg_va.c`
- This brief

## Contract

With both software JPEG plugins and `vajpegdec` visible, RGB input to the
default `nvjpegenc ! nvjpegdec` path reaches EOS and yields at least one decoded
buffer. The output JPEG must negotiate with the selected decoder. Explicit
grayscale output, the software decode switch, and the live VA decoder path keep
their documented behavior.

## Verification

The existing contract test `nvjpeg` is the pre-implementation failure oracle:
it fails with `sampling=RGB` rejected at `vajpegdec`'s sink. The equivalent
software `jpegenc ! jpegparse ! jpegdec` pipeline passes, and `nvjpeg_va`
passes with its standard YUV JPEG fixture. After the fix, rerun both tests on
this AMD host and the host output-options path. Run lint, linker oracle, and
boundary guard before opening the PR.

## Done criteria

The default roundtrip and explicit grayscale/host options pass with the VA
factory present, and the VA-specific test still selects `vajpegdec`.

## Forbidden

Do not edit NVIDIA sources, `includes/`, seam headers, or unrelated elements.
