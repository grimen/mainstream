# RX 7900 XT B1 execution trace, 2026-12-02

YOLO11n public provider wrapper at `cd11a65e`, rocprofv3 1.1.0 / ROCm 7.2.4, 100 calls with ten warm-ups. Agent records identify gfx1100 / RX 7900 XT. All 100 calls launch 120 model kernels on the controlled stream; HIP launch correlation IDs group kernels between consecutive host stream waits. Startup copies are excluded from those groups.

| Post-warm-up quantity | Median |
|---|---:|
| Active model-kernel duration sum | 0.805 ms |
| First-to-last model-kernel span | 1.272 ms |
| HIP kernel-launch API duration sum | 0.357 ms |
| Stream wait duration | 0.708 ms |
| Host wait-to-wait cycle | 2.463 ms |

These quantities overlap and must not be added together. The post-warm-up trace has zero `hipMalloc`, `hipFree`, or `hipDeviceSynchronize` calls, 90 stream waits and 10,800 kernel launches. This supports the allocation-gate result for this observed workload.

Profiled throughput is 398.420 infer FPS versus the separate unprofiled median 466.556. Profiling materially changes host submission and GPU gaps; these timings do not establish uninstrumented bottleneck fractions or pipeline latency. The trace motivates an unprofiled controlled graph-replay experiment in #993 before choosing a runtime correction. No parity claim is made.

The manifest binds the exact binary/model/provider source hashes and profiler version; its binary matches the separately archived provider-buffer comparison. Raw CSV traces, GPU agent info, command, summary and profiler log are preserved in `raw-evidence.tar.gz`.
