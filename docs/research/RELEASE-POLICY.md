# Release, Packaging & Compatibility Policy

## 1. Versioning

- `MAJOR.MINOR.PATCH`: MAJOR = ABI-breaking (never before 2.0; ABI goldens enforce), MINOR = additive elements/properties/functions, PATCH = fixes. Mirrors the ABI rules in TEST-ABI-SPEC §2.
- Release cadence: v0.x monthly during bring-up; upstream-release-triggered release within 2 weeks of a taken DS rebase (PORTING-REBASE §3).
- Compatibility claim string per release: `DS-9.1-compat (elements: X/54, properties: full for supported elements, pyds: lite-1.2)` — generated from the compat test suite, not hand-written.

## 2. Artifacts

| Artifact | Form |
|---|---|
| Debian `.deb` (per supported Ubuntu LTS) | split: `runtime` (libs+plugins), `dev` (headers), `python3-pyds-lite`, `samples` |
| Container images | `:X.Y-runtime-rocm7` (ROCm base), `:X.Y-dev`; tags pin ROCm major |
| Source | tarball + git tag (Apache-2.0 + NOTICE; fork provenance in THIRD-PARTY) |

Install layout mirrors NVIDIA's (`/opt/<name>/lib`, `/opt/<name>/lib/gst-plugins`) so `.pc` and plugin-path overrides in existing tooling keep working.

## 3. Supported matrix (per release, published)

ROCm (7.14.x / 10.x), GStreamer (≥1.24), Ubuntu LTS pair, GPUs (per spec §12; RDNA4 explicitly "VA-only, no rocDecode"), Python (cp310–cp312 per provider-wheel availability). Matrix cell = CI job exists for it.

## 4. Compat/deprecation policy

- Element/property removal: never within MAJOR; deprecated properties warn once, function for two MINORs.
- nvinfer config keys: any key the fork's parser accepts stays accepted (A5 corpus locks this).
- pyds-lite: additive only until full-pyds parity discussion (post-v1).
- Closed-set exclusions (3D/audio/VPI etc.) listed as unsupported *in the release notes*, not discovered by users at runtime.

## 5. Naming & legal per release

Neutral project name (decision pending, ecosystem/NOTES §3 candidates) on every artifact + "not affiliated with NVIDIA" notice; NVIDIA Apache-2.0 attribution/NOTICE intact; no `nv`-prefixed *package* names (element names only, per legal sign-off).
