# Release, packaging, and compatibility policy

The executable workflow and commands are in [`docs/PACKAGING.md`](../PACKAGING.md).
This document defines the policy those artifacts must follow.

## Versioning and release approval

- Use semantic `MAJOR.MINOR.PATCH` versions and `vX.Y.Z` tags.
- Before 1.0, additive and breaking changes use MINOR versions; fixes use PATCH.
  Starting with 1.0, ABI-breaking changes require a MAJOR version and the ABI goldens
  must be updated deliberately.
- release-please proposes versions and release notes from Conventional Commit titles.
  Maintainers review the release PR, then review the resulting draft before publishing.
- A published compatibility claim must come from the current conformance matrix, not
  from a hand-written count. Explicit unsupported paths belong in the release notes.

## Artifacts

| Artifact | Current policy |
|---|---|
| AMD runtime image | `ghcr.io/grimen/mainstream:vX.Y.Z` and `latest` after release publication; ROCm 7.2 / Ubuntu 24.04 initial target |
| Standalone CLI | `mainstream-cli-linux-x86_64.tar.gz` plus SHA-256 attached to the release; no user Python/pip installation |
| Python | Build `pyds` locally first; publish wheels only when their native runtime dependencies and supported Python versions are encoded and tested |
| Source | Git tag and GitHub Release with Apache-2.0, NOTICE, and third-party attribution |
| Debian packages and development image | Future artifacts, not currently published |

The container install root is `/opt/mainstream`, with executables in `bin`, libraries
in `lib`, GStreamer plugins in `lib/gst-plugins`, and Python sources in `python`. Images must not install
NVIDIA's proprietary DeepStream artifacts.

## Supported matrix

A release must state the exact validated host/container combinations rather than
inheriting support from a ROCm version number. The initial validation target is an
AMD RX 7900 XT with ROCm 7.2, Ubuntu 24.04 container userspace, GStreamer, VA-API,
HIP, and MIGraphX. Other GPUs, ROCm versions, Python versions, and operating systems
remain unvalidated until their own acceptance runs pass.

## Compatibility and deprecation

- Do not remove element properties or public functions within a stable MAJOR series.
- Accepted nvinfer configuration keys remain accepted; the corpus locks this behavior.
- Python bindings are additive within a stable MAJOR series.
- Hardware-bound and software-bound exclusions are listed in release notes and never
  represented as passing tests.
