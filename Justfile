# mainstream — developer tasks
# Usage: just <target>   (install: brew install just / cargo install just)

# default: show available targets
default:
    @just --list

# build all Tier-1 libs + tests (native macOS/Linux, no GPU)
build:
    cmake -B build -S src -DCMAKE_BUILD_TYPE=Debug
    cmake --build build -j$(sysctl -n hw.ncpu 2>/dev/null || nproc)

# run all conformance tests
test: build
    ctest --test-dir build --output-on-failure

# run tests under sanitizers (what CI runs)
test-asan:
    cmake -B build -S src -DCMAKE_BUILD_TYPE=Debug \
      -DCMAKE_C_FLAGS="-fsanitize=address,undefined -g" \
      -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
    cmake --build build -j$(sysctl -n hw.ncpu 2>/dev/null || nproc)
    ctest --test-dir build --output-on-failure

# pyds_lite bindings test
test-bindings: build
    python3 tests/bindings/test_pyds_lite.py

# ABI symbol goldens (Tier-3 gate)
oracle: build
    sh tools/linker-oracle.sh build

# boundary guard (no closed-set link edges)
boundary:
    python3 tools/check-link-edges.py src/ docs/audit/CLOSED-SET.md

# format additive C/Python in place (never NVIDIA trees)
fmt:
    sh tools/lint.sh fmt

# style check: clang-format --dry-run, ruff, shellcheck
lint:
    sh tools/lint.sh lint

# all CI gates locally (what the referee checks)
gates: test oracle boundary test-bindings
    @echo "=== ALL GATES GREEN ==="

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

# clean build artifacts
clean:
    rm -rf build/
    find . -name '__pycache__' -type d -exec rm -rf {} + 2>/dev/null || true
