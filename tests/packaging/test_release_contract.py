#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def read(path):
    return (ROOT / path).read_text()


def main():
    dockerfile = read("packaging/container/Dockerfile")
    assert dockerfile.count("FROM ") >= 2, "container must use a build/runtime split"
    assert "cmake --install" in dockerfile
    assert "CMAKE_HIP_ARCHITECTURES" in dockerfile
    assert "-DMAINSTREAM_BUILD_TESTS=OFF" in dockerfile
    amd_deps = read("scripts/install-amd-build-deps.sh")
    assert "libva-dev" in amd_deps and "libdrm-dev" in amd_deps
    install = read("src/cmake/MainstreamInstall.cmake")
    assert 'directory MATCHES "/tests($|/)"' in install
    assert 'output MATCHES "/gst-plugins-[^/]+$"' in install
    for forbidden in ("nvcr.io", "install_artifacts.sh", "deepstream_sdk"):
        assert forbidden not in dockerfile, f"NVIDIA-only packaging input: {forbidden}"

    release = json.loads(read("release-please-config.json"))
    package = release["packages"]["."]
    assert package["release-type"] == "simple"
    assert package["changelog-path"] == "docs/RELEASES.md"
    assert release["draft"] is True, "releases require explicit publication"
    assert release["include-component-in-tag"] is False
    assert release["bump-minor-pre-major"] is True
    manifest = json.loads(read(".release-please-manifest.json"))
    assert manifest["."] == "0.0.0"
    # Without this, release-please proposes 1.0.0 for a 0.0.0 manifest.
    assert release["initial-version"] == "0.1.0"

    workflow = read(".github/workflows/container.yml")
    assert "types: [published]" in workflow
    assert "startsWith(github.event.release.tag_name, 'v')" in workflow
    assert "ghcr.io" in workflow.lower()
    assert "!github.event.repository.private" in workflow
    assert "packaging/container/smoke.sh" in workflow
    assert "push: false" in workflow
    assert workflow.index("Smoke Test Image") < workflow.index("Publish Tested Image")
    assert "disable-passthrough=1" in read("packaging/container/smoke.sh")

    pages = read(".github/workflows/pages.yml")
    assert "python3 site/build_parity.py" in pages
    assert "actions/upload-pages-artifact@v5.0.0" in pages
    assert "actions/deploy-pages@v5.0.1" in pages
    assert "!github.event.repository.private" in pages
    assert "path: site/" in pages

    cli_docs = read("docs/CLI.md")
    assert "pipx install" not in cli_docs
    assert "pip install --user" not in cli_docs
    cli_release = read(".github/workflows/release-artifacts.yml")
    assert "packaging/cli/build.sh" in cli_release
    assert "gh release upload" in cli_release
    assert "startsWith(github.event.release.tag_name, 'v')" in cli_release
    assert "!github.event.repository.private" in cli_release
    assert "mainstream-cli-linux-x86_64.tar.gz" in cli_release
    print("PASS: container, release, Pages, and standalone CLI contracts")


if __name__ == "__main__":
    main()
