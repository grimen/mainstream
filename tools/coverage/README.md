# Coverage ratchet

`scripts/coverage.sh` builds `src/` with `--coverage`, runs the tests and writes
a gcovr report to `build/coverage-report/`. `ratchet.py` then compares the
report with `tests/coverage/baseline.json` so line coverage can only go up.

## Areas

Coverage is judged per area, so a gain in one library cannot hide a loss in
another. A source file belongs to exactly one area:

| File under | Area |
| --- | --- |
| `src/libs/gstelements/<element>/…` | `src/libs/gstelements/<element>` |
| `src/libs/<library>/…` | `src/libs/<library>` |
| `src/bindings/…` | `src/bindings` |
| `src/service-maker/…` | `src/service-maker` |

Files directly in `src/libs/gstelements/` form `src/libs/gstelements`. Files
outside these trees are not judged.

An area's coverage is covered lines divided by instrumented lines, in percent.

## Check

`ratchet.py --xml build/coverage-report/coverage.xml --baseline tests/coverage/baseline.json`
fails (exit 1) when:

- an area in the baseline is below its baseline by more than the tolerance
  (default 0.25 percentage points, `--tolerance`), or
- an area in the baseline is missing from the report.

A new area that is not in the baseline does not fail the check; it is listed
so the baseline can take it. Areas above their baseline are listed as well.
The check prints every area with its baseline, current value and verdict.

## Raising the baseline

`--update` rewrites the baseline from the report. It only raises: an area
keeps its old value when the report is lower, and new areas are added. Use it
after a pull request adds tests, and commit the result in the same pull
request. Lowering an area needs `--update --allow-lower` and a reason in the
pull request.

The baseline file maps each area to its percentage, rounded down to two
decimals, with keys sorted. It records the environment it was measured in
(`environment`), because GPU paths are only covered where a GPU is present.

## CPU vs GPU baselines

- `tests/coverage/baseline.json` is the CPU-only container baseline
  (`scripts/coverage-container.sh`): 68 areas, 43 at 100.00%, 97.33% overall
  line coverage.
- `tests/coverage/baseline-gpu.json` is the RX 7900 XT host baseline, measured
  with HIP, VA-API, MIGraphX, and the GPU host test profiles enabled: 68 areas,
  66 at 100.00%, and the remaining two (`src/libs/analytics` at 98.40% and
  `src/service-maker` at 99.62%) at 100% of reachable lines (99.95% overall).

The two environments are kept in separate files because GPU builds compile and
select device paths (HIP, VA, MIGraphX, OpenCV) and run on a newer host stack
(GStreamer 1.28 / GCC 16), which shifts both covered and instrumented line
counts relative to the CPU container. Pass
`COVERAGE_BASELINE="$ROOT/tests/coverage/baseline-gpu.json"` to
`scripts/coverage.sh` (or `--baseline tests/coverage/baseline-gpu.json` to
`ratchet.py`) when checking or updating a GPU-host run.

## Branches chosen by the GStreamer release

Some sources pick code at compile time with `GST_CHECK_VERSION`. The
`src/libs/gst_helper` query, event and message helpers use the name-based
structure calls from GStreamer 1.26 on and the quark calls before it
(`nvquery.c`, `nvevent.c`, `nvmessage.c`). The coverage container has
GStreamer 1.24, so its report and the baseline measure only the older branch.
The same tests cover the 1.26 branch; measure it on a host with GStreamer
1.26 or later:

```sh
COVERAGE_BUILD_DIR=build/coverage-gst126 COVERAGE_REPORT_DIR=build/coverage-gst126-report \
COVERAGE_TARGETS="test_gst_helper test_latency_meta test_nvmessage test_nvquery test_nvevent" \
COVERAGE_TESTS='^gst_helper' COVERAGE_AREA=src/libs/gst_helper COVERAGE_RATCHET=off \
    scripts/coverage.sh
```

`COVERAGE_TARGETS` builds only the listed targets, `COVERAGE_TESTS` selects
the tests, `COVERAGE_AREA` limits the report to one area, and the ratchet is
off because the baseline is the container's. On GStreamer 1.28.9 (RX 7900 XT
host, 2026-12-13) the report is 100.0% of 661 lines; the container's 1.24
report counts 680 lines for the same area.

## Pinned binaries in a coverage build

`--coverage` changes every binary it builds, so a test that pins the SHA-256
of a built binary cannot match it. Such a test gets a coverage-build switch
from CMake (set only when `CMAKE_CXX_FLAGS` has `--coverage`) and honours it
only for a binary that carries gcov instrumentation. The switch waives that
binary's pin alone; its provenance is then the pinned source, and pins on
committed inputs (models, labels, fixtures) are still compared. A run under
the switch is not acceptance evidence. Example:
`SERVICEMAKER_ACTION_3D_INSTRUMENTED_APP` in `tests/apps/servicemaker_action_3d`.

## Container

`scripts/coverage-container.sh` runs the report in `rocm/dev-ubuntu-24.04:7.2`
with the packages of `scripts/install-cpu-deps.sh`,
`scripts/install-amd-build-deps.sh` and `install-coverage-deps.sh`. The last
adds UCX (`pkg-config ucx`, so nvdsucx builds its UCX transport) and an Avahi
daemon (`nvdsnmos_discovery` publishes and browses through it).
`coverage-entrypoint.sh` starts the system bus and Avahi before the run.

`Dockerfile` prebuilds the same container:

```sh
tar -c scripts/install-cpu-deps.sh scripts/install-amd-build-deps.sh tools/coverage |
    docker build -f tools/coverage/Dockerfile -t mainstream-cov:local -
```
