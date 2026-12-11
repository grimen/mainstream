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
