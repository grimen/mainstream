# Phase 0 Deliverable: EULA Boundary Audit — NVIDIA/DeepStream Monorepo

**Parent plan:** `deepstream-rocm-clone-plan.md` (§4 Phase 0, item 1)
**Date:** 2026-09-16
**Objective:** Produce a component-by-component boundary map separating (a) Apache-2.0 sources we can fork and port from (b) components that depend on EULA-licensed prebuilt binaries (`deepstream-binaries-*`), and size the clean-room reimplementation list that results.

**Why this gates everything:** if the inference backend, muxer internals, or metadata core turn out to be closed binaries, the fork-and-transplant strategy degrades to hybrid (fork + clean-room for the closed seams) and the Phase 2–4 scope estimate changes materially.

---

## 1. Inputs & Ground Truth Sources

| Evidence | Where | What it tells us |
|---|---|---|
| Repo-level license | `LICENSE` (SPDX: CC-BY-4.0 AND Apache-2.0) | Default: source = Apache-2.0 |
| Per-dir license files | `find . -iname 'LICENSE*' -o -iname 'COPYING*'` | Overrides of the default |
| Proprietary payload manifest | `dpkg -L deepstream-binaries-x86_9.1.0_amd64.deb` after install; also `dpkg -c` on the .deb / `tar tzf` on the .tar.gz | Exact list of EULA .so/.a/headers — the definitive "closed set" |
| Artifact installer | `scripts/install_artifacts.sh` | Which files land in `/opt/nvidia/deepstream/deepstream-9.1/` from the proprietary deb |
| Open-source deps installer | `scripts/install_opensource_deps.sh` | The name itself implies a boundary; its contents enumerate the open side |
| Link dependencies | `Makefile` / `meson.build` / `.pc` pkg-config files per component; grep for `-l` flags and `/opt/nvidia/deepstream` paths | Which Apache sources link closed libs |
| Runtime dependencies | `ldd` on built plugins/apps | Confirms the static analysis (some deps hide behind dlopen) |
| Lazy loading | `grep -rn 'dlopen\|g_module_open' src/ includes/ deepstream_libraries/` | Tracker libs, msgbroker adaptors, custom libs loaded at runtime |
| Headers | `includes/` (ds3d, nvdsinferserver, …) vs headers inside the binaries deb | Whether we may recompile Apache sources against repo headers alone |
| Submodule | `deepstream_libraries/` (NVIDIA-AI-IOT/deepstream_libraries, wheel shipped as release asset) | License + closed-lib deps of the helper-library tier |

## 2. Method (ordered)

### Step 1 — Inventory
Enumerate every buildable component:
```
src/gst-plugins/*          → one row per plugin (nvinfer, nvstreammux, nvtracker, nvdsosd, …)
src/utils/*                → one row per utility lib (nvdsmeta, nvdsinfer, …)
src/gst-utils/             → GStreamer helper libs
src/apps/{sample_apps,reference_apps,tao_apps}/  → apps (conformance suite material)
src/service-maker/         → declarative SDK (defer? classify anyway)
deepstream_libraries/*     → helper libs tier
tools/*                    → tooling (inference_builder, yolo_deepstream, …)
includes/*                 → public headers, per subsystem
```

### Step 2 — License scan
Per component: nearest LICENSE/COPYING file, SPDX headers in sources, cross-check `THIRD_PARTY_LICENSES.txt`. Flag any component whose directory carries a non-Apache notice (expected: none, but verify — especially inside `deepstream_libraries`).

### Step 3 — Closed-set extraction (the definitive list)
```
dpkg -c deepstream-binaries-x86_9.1.0_amd64.deb | awk '{print $6}' | grep -E '\.(so|a|h|pc)$'
```
→ table of every proprietary library + versioned symlinks + any headers shipped in the deb. Everything in this list is **RED** (cannot fork, cannot link on AMD anyway).

### Step 4 — Dependency tracing (Apache → closed edges)
For each Apache component, extract link edges:
```
grep -rEn '^-l(nvds|nvbuf|nvdsgst|nvcom)' src/gst-plugins/*/Makefile
grep -rn 'nvds' */*.pc.in */meson.build          # pkg-config deps
grep -rEn '/opt/nvidia/deepstream' build files   # hard-coded sysroot paths
```
Then validate statically-derived edges at runtime after the CUDA-host baseline build:
```
for f in $(find build-output -name '*.so'); do echo "== $f"; ldd $f | grep -i nvidia || true; done
```
Mark each edge: linked-closed-lib (strong) vs dlopen-at-runtime (weak — also real).

### Step 7 — Negative build test (catches hidden coupling) — DEFERRED to CUDA host
Attempt to configure/build the fork **without** `install_artifacts.sh` (no proprietary deb on disk). Components that fail to compile/link due to missing headers/libs = proprietary-dependent, even if their own source is Apache-2.0. Compare failures against Step 4's edge list; discrepancies usually mean headers-only coupling → check whether `includes/` satisfies it.
> **Status 2026-09-16:** Steps 1–4 + 6 executed (see `~/deepstream-audit/`). Step 7 requires the CUDA reference host; static analysis already bounds the expected failure set to the CLOSED-SET.md list plus two suspected false-positives.

### Step 6 — Classify & size
Apply §3 classification to every component row; for each YELLOW/RED component that our runtime actually needs, estimate the clean-room reimplementation effort (interface surface: functions, structs, threading model) → person-week estimate → update Phase 2–4 scope in the parent plan.

## 3. Classification Scheme

| Class | Definition | Disposition |
|---|---|---|
| **GREEN** | Apache-2.0 source, zero closed-lib/dlopen edges | Fork as-is; port backends |
| **YELLOW** | Apache-2.0 source, links/dlopens ≥1 closed lib | Fork + reimplement the closed seam behind a provider interface |
| **RED** | Ships only in `deepstream-binaries-*` (no source in repo) | Clean-room reimplementation against public headers, or defer/drop |
| **OUT** | Not needed by our runtime (e.g., Jetson-specific, TAO-only tools) | Exclude from scope; revisit later |

## 4. Working Hypotheses (to verify — NOT conclusions)

*Expected findings based on repo layout and DS packaging history; every row requires Step 3–5 confirmation:*

| Component (likely) | Hypothesized class | Rationale |
|---|---|---|
| `gst-plugins` GStreamer glue (muxer pad logic, property handling, caps negotiation) | GREEN/YELLOW | Sources published; may link closed helper libs |
| Metadata core (`nvdsmeta`, batch meta) | GREEN/YELLOW | Historically in open libs; CUDA-isms to strip |
| `nvinfer` plugin wrapper + config parser | YELLOW | Source open; backend (`libnvdsinfer_backend`, TensorRT) expected closed |
| ROI/secondary inference path (proc bbox, gathers) | YELLOW | Plugin-side source likely open; kernels/backends closed |
| `nvtracker` plugin | YELLOW | Plugin open; loads tracker .so at runtime (NvMOT ABI) — that's *our* porting seam anyway |
| NvDCF / `libnvds_nvmultiobjecttracker` | RED | Tracker binaries historically closed; we ship open trackers regardless |
| `NvBufSurface` / surface transform libs | YELLOW/RED | API headers open; CUDA impl may be binary-only → core clean-room target |
| `nvv4l2decoder`/`nvv4l2h264enc` elements | YELLOW | Element glue open; V4L2/CUDA internals partially closed |
| `nvdsosd` | YELLOW | Plugin open; rendering lib may be closed (Cairo CPU path expected portable) |
| `nvmsgconv` / `nvmsgbroker` | YELLOW/RED | Conv possibly open; broker adaptors (Kafka/Redpanda/AMQP) historically closed |
| `deepstream_libraries` tier | mixed | Audit independently; Python wheel is a release asset |
| `pyds` bindings | YELLOW | Generated/open bindings over closed+open C libs |
| `service-maker`, DS3D, `nvdsinferserver` | OUT (v1) | Defer; classify for the record |

## 5. Deliverables

1. **BOUNDARY.md** — the boundary map: one row per component (path, class, closed edges, disposition, owner)
2. **CLOSED-SET.md** — verbatim manifest from Step 3 (provenance evidence for legal)
3. **CLEANROOM.md** — sized reimplementation list w/ public-header interface surface per item; person-week estimates
4. **Updated parent plan** — Phase 2–4 scope adjustments + hybrid-strategy go/no-go recommendation
5. **CI guard** — automated check in the fork forbidding new link edges into the closed set (grep link lines in PR CI) so the boundary never silently erodes

## 6. Exit Criteria (audit is DONE when…)

*Status 2026-09-16 — audit executed; results in `~/deepstream-audit/` (README.md, deliverables/):*

- [x] Every component row classified with evidence links (file paths, deb manifest lines, grep evidence; `ldd` evidence pending CUDA host)
- [x] Closed-set manifest captured verbatim and hashed (reproducible evidence)
- [x] Clean-room list sized; parent plan updated or hybrid fallback triggered — **verdict: hybrid fallback NOT needed; net-new clean-room ≈ 15–25 person-weeks** (CLEANROOM.md)
- [x] Legal handoff package assembled: BOUNDARY.md + CLOSED-SET.md + license scan (NOTICE/attribution text still to draft)
- [ ] Negative-build test results recorded (hidden-coupling discrepancies explained) — **requires CUDA reference host; static bound = CLOSED-SET.md + 2 suspected false-positives**

## 7. Preconditions / Dependencies

- CUDA-host reference machine (shared with Phase 0 baseline-build item — do that first, audit second, since the baseline build produces the runtime `ldd` evidence)
- Ability to download release assets (the binaries deb is needed **as evidence only** — EULA applies; do not distribute)
- Note: possession/inspection of the deb for interop planning is normal engineering hygiene, but legal should confirm; nothing from it gets copied into our code — clean-room discipline applies to RED components
