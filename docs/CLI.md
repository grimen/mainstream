# Mainstream CLI

The `mainstream` CLI provides one workflow for greenfield and brownfield DeepStream projects. The standalone Linux x86-64 bundle includes Python and all CLI templates; no pip, pipx, or Python installation is required.

After a release, download `mainstream-cli-linux-x86_64.tar.gz` and its `.sha256` from that release, then:

```bash
sha256sum -c mainstream-cli-linux-x86_64.tar.gz.sha256
tar -xzf mainstream-cli-linux-x86_64.tar.gz
./mainstream-cli-linux-x86_64/mainstream --help
```

From a source checkout, use `./mainstream --help` instead.

The CLI locates a source runtime with `--runtime /path/to/mainstream` or `MAINSTREAM_ROOT`. It can build that runtime explicitly with `mainstream setup`; the AMD runtime container is the other distribution path. See `docs/PACKAGING.md`.

## First project

```bash
./mainstream setup --install-deps   # explicit host package installation
./mainstream quickstart             # guided; auto-selects a suitable demo
```

`quickstart --yes` is the non-interactive form. It builds a missing runtime and prepares documented demo assets, but never authorizes sudo. Setup without `--install-deps` only checks dependencies and builds.

From a checkout with `just`, the same two steps are:

```bash
just ds-setup   # installs host packages only if the dependency check fails, then builds
just ds-demo    # ./mainstream quickstart --yes
```

On the RX 7900 XT a clean `just ds-setup` takes about 2.5 minutes. The first `ds-demo` compiles the detector with MIGraphX (about 70 s); later runs reuse it and finish in about 3 s.

Runtime state stays next to the build:

- The CLI builds a new `build/` tree without the test tree (`-DMAINSTREAM_BUILD_TESTS=OFF`), because the tests need submodules a fresh checkout lacks. An existing tree keeps its setting; `just build` turns the tests back on.
- `MAINSTREAM_MXR_CACHE` defaults to `build/mxr-cache`, so compiled models are reused across runs.
- `GST_REGISTRY` defaults to `build/gst-registry.bin`. A stale `~/.cache/gstreamer-1.0` registry can hide installed elements such as `h264parse`. The Justfile exports the same path for every recipe.
- If the build tree is read-only (an installed runtime), the CLI uses `~/.cache/mainstream`, then a per-user temporary directory.

Set either variable yourself to override it.

Templates:

- `detect`: real YOLO11n ONNX inference on AMD HIP/MIGraphX. The first run downloads only the pinned detector, verifies its SHA256, and creates a person clip. EOS, dummy inference, and zero detections are not accepted as success.
- `video`: H.264 decode, stream mux, OSD, and file output on CPU. **This demo has no inference.** Quickstart labels it explicitly when AMD/MIGraphX detection is unavailable.

```bash
mainstream create detector --template detect
mainstream run detector
mainstream create video-demo --template video
mainstream run video-demo --headless
mainstream run detector --source /path/to/video.mp4
```

Creation does not download or build anything. `run` and `quickstart` prepare the generated project's missing media/model assets. Projects use portable relative paths in `mainstream.toml`; existing non-empty directories are never overwritten.

## Brownfield migration

```bash
mainstream migrate /path/to/project
mainstream migrate /path/to/project --apply --sample-root /path/to/samples --ds-version 9.1
mainstream run /path/to/project
# Without adding a manifest (requires positive version evidence or an override):
mainstream run /path/to/project --config configs/app.txt --ds-version 9.1
```

The detector distinguishes pure DeepStream and Savant applications using pipeline schemas, Python entry points, package metadata, and Docker images. Reports include framework, confidence, entry points, evidence, DeepStream/Savant versions, and compatibility. Mixed projects require an explicit `--framework deepstream|savant` and `--config` selection.

Default migration is read-only. Findings are `supported`, `safe-rewrite`, `manual`, `missing`, `unsupported`, or `unverified`, with a file, key, explanation, and remedy. Reports cover unsupported source/sink types, NVIDIA libraries, TensorRT engines without ONNX, prefixes, and missing assets.

`--apply` adds `mainstream.toml` and makes only line-preserving INI changes: explicit NVIDIA-prefix replacement and `config-file` to `config-file-path`. It writes `<file>.mainstream.bak` before changing a file and refuses to overwrite a backup. Unsupported semantics remain unchanged. YAML is runnable and diagnosed but not rewritten; arbitrary Python, C++, and gst-launch sources are not converted. Migration does not claim that every DeepStream application is drop-in.

### DeepStream version gate

Mainstream targets **DeepStream 9.1** and does not claim backward compatibility with older releases. Versions are detected from `nvds_version.h`, package/binary metadata, Docker image tags, and the adoption manifest.

| Source version | Behavior |
|---|---|
| 9.1 | Supported for static analysis and runtime validation |
| 9.0 or older | `unsupported`; rewrites and execution are blocked |
| Newer than 9.1 | `unverified`; requires `--allow-unverified` for experimental execution |
| Unknown or conflicting | `unverified`; requires positive `--ds-version 9.1` evidence or `--allow-unverified` |

An override never turns an unverified project into a supported one. Older versions remain blocked even with `--allow-unverified`; upgrade the application instead.

### Savant projects

Savant remains the application framework—the migration does not convert the app into a plain DeepStream project. Detection understands Savant's `pipeline` schema and `savant.entrypoint`, checks model formats, and records both Savant and underlying DeepStream versions. `--apply` writes a framework-aware manifest but does not change application YAML or Python.

Automated Savant execution is deliberately blocked for now because environment setup and application-specific validation cannot be inferred safely from EOS. The report gives the unchanged-app command and environment guidance:

```bash
python -m savant.entrypoint path/to/module.yml
```

Use the existing Savant environment described in `README.md#run-savant-pipelines`, with Mainstream first on `GST_PLUGIN_PATH`. `just savant-setup` prepares that environment in one command, and `just savant-demo` runs a complete unmodified Savant module on it (see `tools/savant_demo/README.md`). A future execution adapter must validate application-specific metadata/output before reporting success.

## Diagnosis

```bash
mainstream diagnose [PROJECT]
mainstream doctor [PROJECT] --bundle mainstream-support.zip
mainstream --json diagnose [PROJECT]
```

Checks cover build tools, base GStreamer, the local runtime/plugins, `/dev/kfd`, render nodes, ROCm/MIGraphX, and project references. Failures include a remedy. Warnings identify optional capabilities; a missing GPU fails only a project that needs real inference.

Bundles contain text and JSON reports only. URI credentials, sensitive query values, and home paths are redacted. Project source, models, shell history, and arbitrary environment values are not collected.

## Benchmarks

```bash
mainstream benchmark detector
mainstream benchmark detector --duration 60 --warmup 10 --runs 3
mainstream benchmark detector --release --output results/release.json
```

The runner preserves the original config and creates a temporary sibling config so relative paths keep working. It enables existing deepstream-app performance reporting and file looping, uses a fake sink, and stops with SIGINT. MIGraphX startup/compilation is allowed before measurement: the window starts at the first nonzero PERF interval and leading startup zeros are discarded. Only complete `**PERF:` intervals after warmup are used. Multiple runs report median aggregate and per-source FPS.

The default is a **quick** end-to-end `pipeline_fps` measurement, not an inference-only, latency, zero-copy, or NVIDIA-comparison result. `--release` selects three five-minute runs after warmup; publication and comparison rules remain in `docs/research/BENCHMARK-SPEC.md`.

`mainstream.benchmark.v1` JSON includes the measured intervals, run settings, config hash, redacted command, runtime revision, and host/GStreamer/HIP/MIGraphX manifest. No samples means failure, never a zero-FPS estimate.

## Automation and errors

`--json` provides versioned create/run/quickstart results plus `mainstream.migration.v1`, `mainstream.diagnose.v1`, and `mainstream.benchmark.v1` reports. Exit codes:

| Code | Meaning |
|---|---|
| 0 | Success, or diagnosis with warnings only |
| 1 | Operational or check failure |
| 2 | Command usage error |
| 3 | Migration or execution has manual/missing/unsupported/unverified blockers |

No command edits `includes/`, seam headers, or native runtime code. Dependency installation requires `setup --install-deps`; other system changes and downloads are limited to the documented build/run/quickstart operations.
