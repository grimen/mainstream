# Security & Fuzzing Policy (light, v1)

## Trust boundaries

| Input | Consumer | Policy |
|---|---|---|
| Pipeline/config files (INI/YAML) | nvinfer & app config parsers (A5 corpus) | **fuzzed**: A5 seeds; OSS-Fuzz-style corpus growth; crashes/hangs = CI fail |
| Model files (.onnx/.mxr) | provider parse (A4/B4) | parse errors must be clean (no crash/UB) — ASAN on parse path; untrusted-model use documented as unsupported v1 |
| Media streams | GStreamer va decoders (upstream-hardened) | our decode-contract wrappers must not regress: no raw pointer math on parsed fields; ASAN job on decode smoke corpus |
| Network (msgbroker adaptors) | forked kafka/amqp/mqtt/redis (OSS client libs) | keep client-lib versions pinned + SBOM; no new parser code of our own |
| DMABUF fds | B1 import | fd validation (size/origin) at import; resource-exhaustion guards on import cache |

## Supply chain

- SBOM per release (syft) committed with artifacts (RELEASE-POLICY §2); base images pinned by digest.
- Deps pinned: libva, GStreamer, ROCm libs, OSS client libs — updates via PR with release-note entry (no silent base-image drift).
- Evidence debs and any EULA material never enter build contexts (audit quarantine rule).

## Sandboxing & runtime

- CI containers read-only rootfs where possible; agents (fleet) never hold release-signing credentials; signing keys scoped to CI environment only.
- Our added native code (clean-room libs, HIP kernels) builds with `-fstack-protector-strong`, `_FORTIFY_SOURCE=2`, warnings-as-errors; kernel bounds-checks on every crop/compose rect (B2/B3 tests assert clamping, matching nvvideoconvert's documented clamp-to-bounds behavior).

## Out of scope v1 (documented, not silent)

Multi-tenant isolation, SELinux policy authoring, encrypted media paths, secure boot. Listed in release notes per RELEASE-POLICY §4.
