# Packet A6 — Goldens Capture/Diff Harness

**Model:** GLM · **Wave:** 1 · **Blocked by:** A0

## Objective
The automated behavioral-parity oracle: run identical pipelines on NVIDIA (T4 CI) and AMD, capture msgconv-JSON per frame, normalize, diff, report. Per `docs/research/contracts/README.md` §A5.

## Inputs (read-only)
- Fork `src/utils/nvmsgconv/**` + `includes/nvdsmeta_schema.h` (payload schema — open)
- `docs/research/ci/nv-reference.yml` (workflow skeleton)
- Sample configs/streams conventions from fork `src/apps/sample_apps`

## Ownership
- `tools/goldens/**`, `.github/workflows/goldens-*.yml`, `tests/goldens/**`

## Contract
- **Capture mode:** given a pipeline config + sample video, run with a filesink capturing msgconv minimal-JSON payload per frame; tag with {git-sha, model-hash, config-hash}.
- **Normalize:** strip nondeterminism (wallclock timestamps, frame ticks where variable), round floats to configurable tolerance (default 1e-4 relative), canonical JSON.
- **Diff modes:** strict (detector-only pipelines, deterministic) and statistical (tracker pipelines: compare count/ID-stability distributions, not sequences).
- **Report:** per-frame + per-field diff summary; exit code drives CI.
- Storage: workflow artifacts (LFS when corpus grows); retention policy documented.

## Method
1. Build against the fork's msgconv compiled in CPU/T4 container; validate the tool by diffing a T4 run against *itself* (must be 0-diff) and against a perturbed run (must catch it).
2. Wire T4 capture job; leave AMD job as a manual-dispatch placeholder (hardware week fills it).

## Verification gate (CI)
Self-diff = clean; perturbation test trips; T4 job produces a stored corpus artifact for one sample app (deepstream-test1 config).

## Done means
Parity between our runtime and NVIDIA DeepStream is a number CI computes, not an opinion.

## Forbidden
Running pipelines on GPU from this packet's own code (CI owns execution); normalizing away object-class/bbox content (only timestamps/ticks may be stripped).
