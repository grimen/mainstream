# Packet A0 — Repo, CI & Build Bootstrap

**Model:** GLM · **Wave:** 1 (day 1) · **Blocked by:** —

## Objective
Create the runtime's repo from the NVIDIA/DeepStream fork (tag v9.1.0) and stand up the CI that referees all other packets.

## Inputs (read-only)
- Fork source: clone `https://github.com/NVIDIA/DeepStream.git` @ v9.1.0
- Project artifacts: `~/deepstream-audit/deliverables/{BOUNDARY,CLOSED-SET,CLEANROOM}.md`, `~/deepstream-audit/research/**`
- CI draft: `research/ci/nv-reference.yml`
- Build reference: fork `build/build.sh`, `build/BUILD.md`

## Ownership
- `.github/workflows/**`, `tools/check-boundary.py`, `tools/check-link-edges.py`
- `docs/**` (import of artifacts above), `containers/**`, top-level `Makefile`/CMake scaffolding for `src/libs/**`
- **You are the single owner of all build-system files. No other agent edits Makefiles/CMake.**

## Tasks
1. Import artifacts into `docs/` (audit + research trees, verbatim).
2. Port `nv-reference.yml`: reference-build + negative-build + goldens-upload jobs on GitHub GPU runners (verify exact runner label for the org; T4 expected).
3. Implement `tools/check-link-edges.py`: fail if any build link line references a lib named in `docs/deliverables/CLOSED-SET.md` (v1-critical table).
4. CPU-only x86-64 container that builds Tier-1 scaffold (`src/libs/**` empty libs) with GStreamer dev deps — the loop all clean-room packets verify in.
5. Scaffold `src/libs/{nvds_meta,nvdsgst_meta,gst_helper,bufferpool,tracker,providers,bindings}` per CLEANROOM.md tiers.

## Verification gate (CI)
- CPU container green with empty libs; boundary-guard passes; reference workflow dispatches on T4 (stock fork builds); negative-build job asserts failure set ⊆ CLOSED-SET.md.

## Done means
All other packets can open PRs against a repo where CI runs the four gates (units, linker-oracle hook point, boundary-guard, review label).

## Forbidden
Modifying fork sources outside `src/libs/**`, `docs/**`, `tools/**`, `.github/**`; touching any NVIDIA header.
