---
name: deepstream-parity
description: >
  Dump NVIDIA DeepStream public docs and this repo’s contracts, then create or
  update docs/PARITY.md. Use when the user says “update parity”, “DeepStream
  changelog”, “feature checklist”, “what’s missing vs DeepStream”, “dump
  DeepStream docs”, or runs /deepstream-parity. Re-fetch versioned NVIDIA docs,
  diff against the last dump, restamp date/version tags, and rescore mainstream
  from integration/v0.1 plus packet issues. Never vendor NVIDIA HTML into git;
  never dump EULA binaries.
---

# DeepStream parity dump and rescore

Living checklist: `docs/PARITY.md`. Catalog: `docs/parity/SOURCES.md`. Events: `docs/parity/CHANGELOG.md`. Issues: `docs/parity/ISSUES.md` (epics #169–#180, grouped stories). Cache (not git): `~/.cache/mainstream/deepstream-docs/<ver>/`.

New in-scope PARITY leaf → a **story** under the section epic (do not file one issue per tiny leaf; do not duplicate #154–#158). Every story: Effort, Box, AMD, **Priority (P0–P3)**, Parent epic, Refs #55. Priority is pipeline-unblock class on GitHub issues + `docs/parity/ISSUES.md`, not a RICE score and not a PARITY leaf column. Do not invent Reach/Impact numbers.

Work in a worktree from `origin/integration/v0.1`. Do not edit `includes/` or the two seam headers. Do not implement missing features in the same turn unless the user asked.

## Status vocabulary

Every leaf row uses lifecycle × completeness, plus **Effort** (t-shirt, remaining work, no calendar time), **Box** (this PC), and **AMD** (portable stand-in).

| Field | Values |
|---|---|
| Lifecycle | `planned` · `progress` · `done` |
| Completeness | `none` · `partial` · `full` |
| Feasibility | `ok` · `near-impossible` |
| Effort | `S` localized wrap · `M` one packet · `L` crosses elements · `XL` new stack · `—` nothing left / not wrapping |
| Box | `cpu` host CPU · `gpu` AMD GPU (HIP/VA/MIGraphX) · `n` not this box (NVIDIA host or not wrapping) |
| AMD | HIP / VA-VCN / MIGraphX / GStreamer / OSS — keep the DeepStream name |
| Priority | `P0` GPU spine · `P1` app/developer contract · `P2` completeness · `P3` later/parked. Issues only, not PARITY leaves. |

Compact cell: `progress · partial`. If infeasible: `planned · near-impossible` and the Notes column **must** say why.

**`near-impossible` = no GPU-accelerated ~1:1 implementation** (no HIP / VA VPP / VCN / MIGraphX path that does the same work on the GPU). A GPU stand-in is `planned`/`progress`/`done` **on the existing feature row**, not a second row. NVIDIA packaging of the same job (TensorRT `.engine` vs ONNX, NVDEC vs VA) is a note, not a new leaf.

**IPlugin is not packaging.** Frozen `includes/nvdsinfer_custom_impl.h` (`NvDsInferPluginFactoryRuntimeGet`, `nvinfer1::IPlugin`) is a developer interface. Keep it as its own leaf: map enqueue/serialize/dims onto HIP + MIGraphX custom ops, same `custom-lib-name` load, assuming GPU infer works. Do not collapse it into ONNX infer or into bbox parsers (`NvDsInferParseCustomFunc` is a different symbol).

Never write “use X instead” on a near-impossible row — that means the row is the wrong bucket. §14 may be empty. Every new or edited leaf must have Effort (S/M/L/XL/—), Box (`cpu`/`gpu`/`n`), and AMD. Do not put hours, days, or weeks in Effort. `Box=n` only for NVIDIA-host goldens or out-v1 products. This PC (CPU + AMD GPU) is `cpu` or `gpu`. Every new or edited **story** must set **Priority** (P0–P3) on the GitHub issue and in `docs/parity/ISSUES.md`. P0 sequence: #154 → #156 → #155 → #157. Epics inherit the highest open child; do not label epics P0–P3. #9 is a role; #33/#55 are a pre-release gate (not P0–P3).

- `done · partial` is allowed (shipped a subset and stopped).
- OUT-v1 is only NVIDIA products/tools/removed APIs we are not wrapping (TAO the product, Graph Composer, RIVA ASR, sample-app zoos). Gst element names with a portable backend are `planned`.
- **DeepStream Libraries** (section 12): the `deepstream_libraries-*.whl` CUDA meta-installer is not shipped. Map each module API: CV-CUDA (Apache-2.0) → HIP `cvcuda.*`; nvImageCodec (Apache-2.0) → turbojpeg/libtiff/OpenCV/VA (not CUDA nvJPEG extras); PyNvVideoCodec (MIT wrapper, Video Codec SDK underneath) → VCN/VA / `nvv4l2*` Python. Do not treat the bundle as a single out-v1 blob.
- Evidence is a path, test, or issue. Empty evidence is not `done`.
- Score from `integration/v0.1` + open packet issues, not from stale `docs/STATUS.md`.

## Dump (never commit the cache)

1. Resolve NVIDIA version: user argument, else the baseline in `docs/parity/SOURCES.md` header, else `9.1`.
2. Run from repo root:

```bash
.grok/skills/deepstream-parity/scripts/dump-deepstream-docs.sh --version <ver> --tag v<ver>.0
```

Cache lands at `~/.cache/mainstream/deepstream-docs/<ver>/` with `MANIFEST.tsv` and `META.txt`.

Forbidden fetches: `deepstream-binaries-*.deb`, full SDK debs, NGC containers, closed `.so` files, anything under `docs/audit/CLOSED-SET.md` as a binary.

License: GitHub `NVIDIA/DeepStream` docs are CC-BY-4.0; source is Apache-2.0. `docs.nvidia.com` website terms are unverified (`docs/legal/COMPLIANCE-AUDIT.md` Q-L3) — cache locally, quote short facts with URL, do not vendor HTML into git.

3. Refresh `docs/parity/SOURCES.md` from `MANIFEST.tsv`: URL, license, NVIDIA version, fetch date, HTTP status, cache path. Keep the repo-local contract list (SPEC, BOUNDARY, CLOSED-SET, ELEMENTS, PORTING-MATRIX) as path references, not copies.

## Diff NVIDIA progress

Compare this dump to the previous cache directory (or git history of SOURCES.md):

1. `nvidia-text/DS_Release_notes.html` — new bullets under the latest DS version heading.
2. `nvidia-text/DS_plugin_Intro.html` — new `DS_plugin_gst-*` pages.
3. `github/gst-plugins-dirs.txt` vs last dump — new plugin directories.
4. `github/release.json` tag/date.

For each new or changed NVIDIA feature: add or edit a `docs/PARITY.md` row. Tag the row with the **new** DS version. Do not silently restamp old rows’ NVIDIA version.

When NVIDIA ships 9.2 / 10.0: dump a **new** cache directory. Do not overwrite 9.1.

## Rescore mainstream

Walk, in order:

1. `src/libs/` and `src/libs/gstelements/` on `origin/integration/v0.1`.
2. `tests/` (unit + `tests/apps/*` live EOS).
3. Open GitHub issues labeled `packet` (holes such as #154–#158).
4. `docs/audit/BOUNDARY.md` GREEN/YELLOW/RED/OUT and `docs/audit/CLOSED-SET.md`.

Update lifecycle/completeness/evidence. Refresh the PARITY.md header stamps:

```
NVIDIA baseline: DeepStream <ver>  (git tag, date)
Docs dump:       YYYY-MM-DD  cache ~/.cache/mainstream/deepstream-docs/<ver>
Mainstream tree: integration/v0.1 @ <short-sha>
Last scored:     YYYY-MM-DD
```

Recount the §0 scoreboard. Append one event to `docs/parity/CHANGELOG.md`.

## Tree (do not flatten)

Keep `docs/PARITY.md` headings:

0. Scoreboard
1. Memory and surfaces
2. Metadata
3. Inference
4. Stream graph
5. Convert / OSD / analytics
6. Codecs
7. Tracking
8. Messaging
9. Apps and bindings
10. REST / IoT / observability
11. Python / Service Maker
12. DeepStream Libraries (CV-CUDA, nvImageCodec, PyNvVideoCodec)
13. OUT-v1 (products/removed APIs only)
14. Near-impossible (may be empty)

## Stop

Do not rewrite `docs/STATUS.md` except a one-line pointer at the top. Do not start implementation packets from a dump/rescore turn.
