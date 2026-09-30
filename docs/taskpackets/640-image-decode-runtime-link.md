# Packet #640 — real runtime link for image-decode acceptance

**Issue:** #640 · **Parent acceptance:** #451 · **Base:** `integration/v0.1`
**Status:** CPU-first draft; AMD acceptance deferred to the #451 gate.

## Boundary and ownership

This is a runtime/build follow-up to the unmodified `deepstream-image-decode-test` sample. The packet owner may add a standalone link target and tests under a new `tests/apps/issue_640/` tree. Changes to shared build files or `src/libs/gst_helper/` belong to A0 and A10 respectively and require their review/coordination; do not fold them into #451's app-test ownership. The #451 test and fixture tree, upstream sample, `includes/`, seam headers, and closed-set binaries are outside this packet. Any unavoidable upstream source change needs an in-file notice and a `patches/` entry; this packet should not need one.

## Contract to prove

Provide a separately built acceptance binary from the original `src/apps/sample_apps/deepstream-image-decode-test/deepstream_image_decode_app.c` linked against mainstream runtime implementations. In particular, `gst_nvmessage_is_stream_eos` and `gst_nvmessage_parse_stream_eos` must resolve from a real implementation. `tests/apps/test3_multiuri/gst_nvmessage_standin.c`, `tests/libs/gstelements/eglsink/stubs/cuda_runtime_stub.c`, and equivalent stand-ins are forbidden in this binary's transitive link.

The build manifest must identify every runtime library, the exact source commit, and the binary path consumed by #451's acceptance launcher. No test-only implementation may satisfy a missing runtime symbol. Fail configuration or linking clearly if the required implementation is absent; do not silently produce a CPU-only stand-in executable.

## Verification gate, written before implementation

1. A CPU link oracle builds the actual sample source and inspects link inputs and the resulting dynamic/static symbol provenance. It rejects either stream-EOS stand-in, unresolved symbols, and accidental use of EULA binaries.
2. A negative oracle removes the real message implementation from the link and requires failure at the two named symbols. This establishes that the acceptance binary depends on the runtime implementation.
3. A CPU message contract test constructs valid and invalid stream-EOS messages and checks recognition, stream ID extraction, and false/invalid-message behavior against the open `includes/gst-nvmessage.h` API contract. It must not mirror implementation internals.
4. The #451 launcher is pointed at the registered binary and verifies its identity before the AMD run. With the required AMD plugins, model, and media, #451 remains responsible for decode, detections, and EOS. Missing required prereqs in an explicitly requested AMD gate fail; ordinary CPU runs report the deferred gate.

Run the applicable local CMake/CTest/linker-oracle and boundary checks. Do not require GitHub Actions as a gate. The AMD test is run only when GPU ownership is released for this packet; a default sandbox hiding `/dev/kfd` is not proof of missing hardware.

## Done

The unchanged sample links to real runtime message APIs, the provenance and negative oracles pass locally, #451 consumes that exact binary, and the relevant AMD acceptance test passes. An implementation PR uses `Closes #640` and `Refs #55`; keep #451 open until its own full gate passes. Do not close this issue on a draft or CPU-only result.
