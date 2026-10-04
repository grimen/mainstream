# Unmodified test3 portable NVMM acceptance (#534)

The existing `deepstream_test3_host_{uri,yml,perf}` CTests compile the upstream
`deepstream_test3_app.c` unchanged. Their generated H.264 MP4 fixtures use
GStreamer `videotestsrc` patterns 18 and 1 (no random seed), 30/1 fps,
640×480 for 10 frames and 320×240 for 14 frames. The runner must record
SHA-256 of each generated clip in the evidence file; the hash is not fixed
because host encoder versions can alter MP4 bytes. Frame counts and dimensions
have zero tolerance. URI/YAML require 10 and 14 per-source frames and EOS.
Performance mode sets file-loop and is deliberately stopped by `timeout`:
each source must exceed its original count and aggregate EOS must be false.

`verify_nvmm_evidence.py` is an independent contract oracle for a future
per-source pad/buffer collector. For each source, it requires the exact
`cb_newpad` `video/x-raw(memory:NVMM)` caps, observed DMABuf/VAMemory/HIP
backing, a positive backing verification, clip hash, frame count, and EOS
state. Host-only `SystemMemory` cannot pass under NVMM caps. The current app
prints aggregate frame counts and does **not** expose per-source caps or
backing; no real collector is implemented in this CPU-only draft.

The runner now treats `cb_newpad`'s missing-NVMM decoder rejection as a failure,
never an optional-plugin skip. Set `TEST3_REQUIRE_NVMM_EVIDENCE=1` for the AMD
acceptance run. Until an independent pad/buffer collector writes
`TEST3_NVMM_EVIDENCE`, that opt-in fails unconditionally before app execution;
even a hand-authored, schema-valid file cannot bypass the missing collector.
After the real collector is wired in, compare its mode and generated clip
hashes against the runner's actual mode and clips before accepting it. This
draft's five CPU-only unit tests cover the oracle and these mismatch cases; they
do not claim that URI/YAML/performance pipeline acceptance has passed.

Host acceptance is the three registered ctests, not `TEST3_REQUIRE_NVMM_EVIDENCE`.
That opt-in still refuses to run until a separate pad/buffer collector exists.
The ctests do not set it. On the RX 7900 XT, `nvv4l2decoder` negotiates
`memory:NVMM`, so the unmodified `cb_newpad` links the pad and the runner
checks EOS, fixed-box counts, and the file-loop stop.

```sh
cmake -G Ninja -S src -B build/host \
  -DCMAKE_C_COMPILER=/usr/bin/gcc -DCMAKE_CXX_COMPILER=/usr/bin/g++
cmake --build build/host --target deepstream_test3_host_run_deps
HIP_VISIBLE_DEVICES=0 ctest --test-dir build/host -j1 -V \
  -R '^deepstream_test3_host_(uri|yml|perf)$'
```

On 2026-10-04 those three tests passed twice in a row with
`HIP_VISIBLE_DEVICES=0` on renderD128 (PCI 1002:744c, gfx1100). URI and YAML
printed `End of stream`, `Deleting pipeline`, and 24 fixed-box frame lines.
Performance mode printed `PERF_STOP: app timeout rc=124` and more frame lines
than the 24 clip frames, with no `End of stream`.
