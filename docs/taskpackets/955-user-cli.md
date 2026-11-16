# Packet 955 — Mainstream user CLI

Issue: #955 · Branch: `packet/955` · Owner: CLI packet

## Ownership

- `tools/mainstream_cli/**`
- `tests/tools/mainstream_cli/**`
- `docs/taskpackets/955-user-cli.md`
- `docs/CLI.md`
- `mainstream`, `pyproject.toml`
- `README.md`, `Justfile`, `flake.nix`, `ruff.toml` only for CLI integration
- `.github/CODEOWNERS` only for this packet's ownership entries
- `scripts/fetch-models.sh`, `scripts/install-cpu-deps.sh` only for focused model fetch and CLI build/test dependencies
- `tools/lint.sh` only to add the CLI tree
- `tests/CMakeLists.txt` only to register `tests/tools/mainstream_cli`
- `docs/models-info/README.md` only for focused model-fetch documentation

## Contract

Provide a Python 3.11+ `mainstream` CLI, usable as `./mainstream` from a checkout and as an installed console script, with no third-party runtime Python dependencies.

Commands:

- `quickstart`: guided, resumable diagnose → optional setup → create → asset preparation → run.
- `setup`: dependency verification and runtime build; dependency installation only with explicit `--install-deps`.
- `create`: greenfield `detect` (real YOLO11n/MIGraphX) and `video` (CPU, explicitly no inference) projects with portable `mainstream.toml`.
- `run`: execute a generated or adopted deepstream-app INI/YAML config without dummy-inference success claims.
- `migrate`: auto-detect pure DeepStream versus Savant projects with evidence and explicit overrides; detect DeepStream source versions and block unsupported (<9.1) or unverified execution/rewrites unless explicitly allowed. Read-only compatibility report by default; opt-in conservative INI rewrites with backups and a manifest. YAML and arbitrary source files are not rewritten. Savant adoption reports preserve the application framework and document the required unchanged-app execution path; Savant execution is blocked until app-specific validation is automated.
- `diagnose` / `doctor`: host, runtime, GPU, and project checks with remedies, versioned JSON, and redacted support bundles.
- `benchmark`: quick pipeline FPS from complete existing `**PERF:` intervals, optional repeated medians and release methodology, versioned JSON plus environment manifest.

Exit codes: 0 success, 1 operational/check failure, 2 usage, 3 blocked migration.

Reuse existing setup/build scripts, deepstream-app, model hashes, and performance output. Never silently select dummy inference, install packages, invoke sudo, download assets, or overwrite user files.

## Tests first

Derive black-box tests from this contract, existing sample configs, Savant's module schema, and the documented PERF format. Cover templates, DeepStream/Savant/mixed detection, supported/older/newer/unknown/conflicting versions and overrides, dry-run/apply migration, diagnostics/redaction, PERF parsing and aggregation, focused model fetch, source/installed entry points, and real CPU/AMD workflows.

## Verification gate

- `python3 -m unittest discover -s tests/tools/mainstream_cli -v`
- `scripts/fetch-models.sh --help` and focused-fetch tests without uncontrolled downloads
- Generated CPU video project run and benchmark with non-empty real samples
- AMD real YOLO11n detection with no dummy passthrough and detected objects
- Temporary virtualenv installation and console invocation outside the checkout
- `just gates`

## Done criteria

All commands and both templates work as documented; JSON/exit-code behavior is tested; generated projects contain no local checkout paths; dry-run migration is non-modifying; benchmark JSON contains measured samples and environment provenance; documentation explains CPU/no-inference and migration limitations; local gates pass; PR contains `Closes #955` and `Refs #55`.

## Forbidden

No changes to `includes/`, seam headers, closed-set linkage, native runtime behavior, or unrelated packets/files. No blanket drop-in compatibility claim, fake benchmark values, source-to-source rewriting of arbitrary applications, or automatic system mutation.
