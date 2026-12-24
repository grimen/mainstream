# mainstream — developer tasks
# First-time setup: sh scripts/bootstrap-dev.sh (installs just and Nix if missing).
# Optional shortcut after setup: just <target>.

# A stale or partial ~/.cache GStreamer registry can hide installed elements
# (h264parse) from configure checks; every recipe uses one in build/ instead.
export GST_REGISTRY := env_var_or_default("GST_REGISTRY", justfile_directory() + "/build/gst-registry.bin")

# default: show available targets
default:
    @just --list

# Nix CPU shell (GStreamer/yaml-cpp/cmake, rdkafka, hiredis). HIP/ROCm stay on host /opt/rocm.
dev:
    nix develop

# Host packages (apt/pacman); inside Nix, verify without sudo.
deps:
    sh scripts/install-cpu-deps.sh

deps-check:
    sh scripts/install-cpu-deps.sh --check

# Optional ORT + MIGraphX EP (Nix ROCm). First `nix build` is hours; not default.
dev-ort:
    nix develop .#ort-mgx

# Assert flake CPU deps (+ host hipcc when /dev/kfd exists).
dev-check:
    nix develop --command sh scripts/check-devshell.sh

# Pure Nix evaluation of CPU packages (no GPU). Same as `nix flake check`.
dev-eval:
    nix flake check

# build all Tier-1 libs + tests (native macOS/Linux, no GPU)
build:
    cmake -B build -S src -DCMAKE_BUILD_TYPE=Debug -DMAINSTREAM_BUILD_TESTS=ON
    cmake --build build -j$(sysctl -n hw.ncpu 2>/dev/null || nproc)

# run all conformance tests
# One job when /dev/kfd exists. Two HIP processes on this 7900 XT fault each other.
test: build
    ctest --test-dir build --output-on-failure -j$( [ -e /dev/kfd ] && echo 1 || (nproc 2>/dev/null || sysctl -n hw.ncpu) )

# DeepStream feature parity: run the suite, then report every DeepStream 9.1 doc
# page and upstream app (tests/parity/features.tsv) as pass / fail / not proven /
# no test. Writes build/parity.md and build/parity.json (input for site/build_parity.py).
parity: build
    -ctest --test-dir build --output-junit parity-junit.xml --output-on-failure -j$( [ -e /dev/kfd ] && echo 1 || (nproc 2>/dev/null || sysctl -n hw.ncpu) )
    python3 tools/parity/report.py --build build --junit build/parity-junit.xml --out build/parity.md --json build/parity.json

# run tests under sanitizers (what CI runs)
test-asan:
    cmake -B build -S src -DCMAKE_BUILD_TYPE=Debug \
      -DCMAKE_C_FLAGS="-fsanitize=address,undefined -g" \
      -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
    cmake --build build -j$(sysctl -n hw.ncpu 2>/dev/null || nproc)
    ctest --test-dir build --output-on-failure -j$( [ -e /dev/kfd ] && echo 1 || (nproc 2>/dev/null || sysctl -n hw.ncpu) )

# native CPU line coverage (HTML, text, and Codecov XML reports)
coverage:
    sh scripts/coverage-container.sh

# standalone Linux CLI archive (no user Python/pip required)
package-cli:
    sh packaging/cli/build.sh

# pyds_lite bindings test
test-bindings: build
    python3 tests/bindings/test_pyds_lite.py

# User CLI unit tests (also registered as mainstream_cli_unit in CTest)
test-cli:
    python3 -m unittest discover -s tests/tools/mainstream_cli -v

# ABI symbol goldens (Tier-3 gate)
oracle: build
    sh tools/linker-oracle.sh build

# boundary guard (no closed-set link edges)
boundary: build
    python3 tools/check-link-edges.py src/ docs/audit/CLOSED-SET.md --build-dir build

# format additive C/Python in place (never NVIDIA trees)
fmt:
    sh tools/lint.sh fmt

# style check: clang-format (incl. .cu/.hip), ruff, shellcheck, nixfmt, statix
lint:
    sh tools/lint.sh lint

# all local gates (dependency and lint checks before costly tests).
gates: deps-check lint test oracle boundary test-bindings
    @echo "=== ALL GATES GREEN ==="

# one-command DeepStream setup: host deps (only when missing) + runtime build (mainstream CLI)
ds-setup:
    #!/bin/sh
    set -e
    mkdir -p build
    # same build-local registry the CLI uses; a stale ~/.cache one hides elements
    if GST_REGISTRY="$PWD/build/gst-registry.bin" sh scripts/install-cpu-deps.sh --check >/dev/null; then
        ./mainstream setup
    else
        ./mainstream setup --install-deps
    fi

# flagship DeepStream demo: YOLO via MIGraphX on AMD, labelled CPU video demo elsewhere
ds-demo *args:
    ./mainstream quickstart --yes {{args}}

# one-command Savant setup: checkout, venv, model, media, build (tools/savant_demo)
savant-setup:
    sh tools/savant_demo/setup.sh

# flagship Savant demo: detect + track + draw on the road-traffic clip (AMD GPU)
savant-demo *args:
    {{env_var_or_default("SAVANT_VENV", justfile_directory() + "/.venv")}}/bin/python tools/savant_demo/demo.py {{args}}

# GST_PLUGIN_PATH for gst-inspect / gst-launch against the local build
plugin-path:
    @echo "{{justfile_directory()}}/build/gst-plugins"

# example: GST_PLUGIN_PATH=$(just plugin-path) gst-inspect-1.0 nvvideoconvert

# generate nvinfer config corpus
fixtures:
    python3 tools/fleet/gen-nvinfer-fixtures.py

# regenerate element inventory
elements:
    python3 tools/gen-elements.py src/ > docs/research/ELEMENTS.md

# spawn an agent packet (requires herdr)
spawn ID:
    sh tools/fleet/spawn-packet.sh {{ID}}

# Ignored products under build/. build/BUILD.md and build/build.sh are tracked.
clean:
    git clean -fdX build
    find . -name '__pycache__' -type d -exec rm -rf {} + 2>/dev/null || true
