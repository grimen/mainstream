# Packaging and releases

## Current status

Mainstream has an AMD/ROCm runtime container definition (building cleanly from
a submodule-free clone via `-DMAINSTREAM_BUILD_TESTS=OFF`), standalone Linux CLI
packaging, and release automation. Versions are listed on the
[releases page](https://github.com/grimen/mainstream/releases). Publishing a release
pushes the `ghcr.io` container and attaches the CLI archive, as described under
[Release flow](#release-flow). The `deepstream_dockers/` tree and
`scripts/install_artifacts.sh` are NVIDIA's upstream packaging paths; the
Mainstream container does not use them or install proprietary DeepStream
artifacts.

## AMD runtime container

Build from the repository root with Docker or Podman:

```sh
podman build -f packaging/container/Dockerfile -t mainstream:dev .
```

The multi-stage build uses ROCm 7.2 on Ubuntu 24.04. It compiles Mainstream,
stages executables in `/opt/mainstream/bin`, shared libraries in
`/opt/mainstream/lib`, GStreamer plugins in `/opt/mainstream/lib/gst-plugins`, and Python sources in `/opt/mainstream/python`,
and builds the `pyds` wheel locally. The runtime stage installs the wheel and
sets the required plugin, library, and Python search paths.

Run the CPU-only image checks:

```sh
packaging/container/smoke.sh mainstream:dev
```

On an AMD host, also exercise real device access and an eight-frame HIP pipeline:

```sh
SMOKE_GPU=1 packaging/container/smoke.sh mainstream:dev
```

Run the image's default plugin inspection directly:

```sh
podman run --rm \
  --device /dev/kfd --device /dev/dri \
  -e HIP_VISIBLE_DEVICES=0 -e MAINSTREAM_VA_RENDER_DEVICE=128 \
  mainstream:dev
```

The CLI is also installed in the image and discovers `/opt/mainstream` automatically:

```sh
podman run --rm -v "$PWD:/work" mainstream:dev mainstream --help
```

Add the AMD devices shown above when running a project. The container and standalone
CLI are alternative host-side entry points; neither requires a user pip install.

Set `MAINSTREAM_DRI_DEVICE` for the smoke script when the AMD render node is not
`renderD128`. Applications can mount models and media under `/work`. Custom CUDA
kernels still need a HIP port; the image does not provide CUDA/TensorRT emulation.

## Standalone CLI

Build the host-side CLI without requiring users to install Python or pip:

```sh
just package-cli
```

The output is `build/cli/mainstream-cli-linux-x86_64.tar.gz` plus a SHA-256 file.
The archive contains the executable, templates, and license notices. The build checks
`--version` and project creation without GPU access. See `docs/CLI.md` for use.

## CI

`.github/workflows/container.yml` builds the image and runs its CPU-only smoke
test for relevant pull requests and `main` changes. It never publishes from those
events. The AMD smoke test remains a local hardware gate.

## Release flow

Releases use Conventional Commit titles from squash-merged PRs and
`.github/workflows/release-please.yml`:

1. A push to `main` lets release-please create or update a release PR. The PR
   updates `.release-please-manifest.json` and `docs/RELEASES.md`. The upstream
   NVIDIA `CHANGELOG.md` is not used for Mainstream releases. The workflow then runs
   `packaging/release/old_references.py`, because issue numbers in commits from before
   2026-12-24 belong to the earlier private repository.
2. Review the proposed semantic version, compatibility notes, documented
   exceptions, and changelog. Before 1.0, feature and breaking releases use minor
   versions; fixes use patch versions.
3. Merge the release PR. release-please creates a **draft** GitHub Release and its
   `vX.Y.Z` tag. Merging the PR does not publish a release or container.
4. Review the draft. Publish it only when the release is intentionally ready.
5. Publication triggers both artifact workflows on a public repository. One builds and
   smoke-tests the image before pushing versioned and `latest` tags to
   `ghcr.io/grimen/mainstream`; the other builds and tests the standalone CLI, then
   attaches its archive and checksum to the release.

Both artifact workflows have an additional `!github.event.repository.private` guard.
A private-repository release cannot publish either artifact. Both also skip releases
whose tag does not start with `v`, so a page that only hosts files builds nothing.
Keep releases as drafts until artifacts, release notes, and public visibility are
intended.

The initial manifest version is `0.0.0`, which release-please treats as "never
released". `initial-version` in `release-please-config.json` makes the first release PR
propose `0.1.0`; without it the proposal is `1.0.0`. The bootstrap SHA limits the first
changelog to changes after the 2026-11-16 documentation refresh; release-please ignores
it after the first release PR.
