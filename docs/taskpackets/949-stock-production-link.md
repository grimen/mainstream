# Packet 949 — stock test1–test4 production-only link

Issue: https://github.com/grimen/mainstream/issues/949
Parent: #427

## Contract

The pinned NVIDIA test1–test4 application sources must compile unchanged and link only against production Mainstream libraries. No per-test source, CUDA/TensorRT shim, message/object-encoder stand-in, plugin substitute, behavior-changing define, or process hook is part of strict acceptance. All four binaries must reach EOS on the RX 7900 XT with their existing application-specific evidence.

## Ownership

- `docs/taskpackets/949-stock-production-link.md`
- `tests/apps/issue_758/**`
- `tests/apps/sample_test1/**`
- `tests/apps/test2_e2e/**`
- `tests/apps/test3_multiuri/**`
- `tests/apps/pipeline_live/**`
- `tests/libs/gstelements/eglsink/CMakeLists.txt`
- `docs/PARITY.md` (test1–test4 evidence only)
- `docs/parity/CHANGELOG.md` (one entry)

Do not edit frozen `includes/` or unrelated applications/runtime components.

## Verification

- The strict audit rejects every per-test stand-in family and proves the application source hashes.
- test1–test4 stock binaries run to EOS on the RX 7900 XT with real VA decoding and existing functional evidence.
- Relevant CTests and native project gates pass on the AMD host.

## Done

The issue's Done criteria pass locally, the branch contains only owned changes, and the PR contains `Closes #949` and `Refs #55`.
