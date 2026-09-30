# Packet #475 — hardware and out-of-v1 app registry

**Issue:** [#475](https://github.com/grimen/mainstream/issues/475) · **Refs:** #55
**Base:** `integration/v0.1` · **Nature:** tracking/evidence packet, not an app-port packet.

## Ownership and boundary

Own this packet and the issue’s app-verification inventory only. No application source, model, `includes/`, seam header or upstream NVIDIA file changes are authorized here. Source samples are reference call sites, not evidence that their proprietary dependencies can run on AMD. Before any listed app enters implementation, create a separate app issue and packet with its own ownership and gate. Do not read EULA binaries or link from `docs/audit/CLOSED-SET.md`.

## Registry contract

Maintain one row per listed app with current scope, dependency issue, required fixture/hardware, acceptance oracle and evidence state:

| App | Present status | Condition for a later verification issue |
| --- | --- | --- |
| `deepstream-multigpu-nvlink-test` | Not verified | #315 plus two AMD GPUs with xGMI/Infinity Fabric or documented PCIe P2P fallback; prove inter-device transfer without host staging and equal detections to a single-device run. |
| `deepstream-3d-depth-camera` | Not verified | #359 plus a RealSense D4xx and librealsense, or a lawful recorded `.bag`; prove positive depth-frame and point-cloud counts. |
| `deepstream-3d-lidar-sensor-fusion` | Out of v1 | Separate clean-room DS3D mixer/inference scope, portable models and nuScenes/V2X data; no CUDA-BEVFusion or closed-set component may be assumed. |
| `deepstream-vllm-plugin` | Out of v1 | Separate ROCm vLLM/VLM and Kafka scope; prove one response per defined segment with provenance for model and input. |

For every row, distinguish **not run**, **blocked by dependency**, **out of v1**, **verified** and **failed**. A missing GPU, camera, model or broker must never be recorded as a pass. Link any later issue/packet and its exact acceptance evidence from #475. Do not combine these four apps into one implementation PR.

## Verification and done

The CPU-only gate is an audit of issue links, open/closed dependency state, hardware/data prerequisites and wording against the public source call sites. There is no GPU gate for this registry packet and no claim that an app ran. #475 is done only when each row either has a specific verification issue (once prerequisites and v1 scope allow it) or is explicitly documented as not verified/out of v1; keep the issue open if a row is ambiguous. A future app implementation uses its own `Closes #<app issue>` and `Refs #55`. This packet PR references #475 and #55 and must not close #475 by itself.
