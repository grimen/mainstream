---
name: deepstream-parity
description: >
  Report DeepStream feature parity from the test suite and keep the parity
  map complete against the official DeepStream docs and apps. Use when the
  user says "update parity", "parity report", "what's missing vs DeepStream",
  "new DeepStream version", "dump DeepStream docs", or runs
  /deepstream-parity. Never writes a status file: parity is what
  `just parity` measures. Never vendor NVIDIA HTML into git; never fetch
  EULA binaries.
---

# DeepStream parity

Parity is what the test suite proves on the machine that ran it. Nothing in
the repo records a pass or fail by hand.

- **Features are DeepStream's own.** Every page of the official DeepStream
  docs (`tests/parity/ds-docs-9.1.tsv`, page names and titles only) and every
  app directory in the pinned upstream app trees (`UPSTREAM_APPS` in
  `tools/parity/report.py`: SDK sample apps, Service Maker apps, reference
  apps, `deepstream_python_apps`, TAO apps, `yolo_deepstream`, Savant
  samples). An `app:<tree>` row holds tests that cover a whole tree.
- **Map:** `tests/parity/features.tsv`. Columns: `source`
  (`docs:<page>[#<section title>]` or `app:<repo path>`), `feature`, `tests`
  (regex, full match against CTest names), `scope` (`in`; `out` when it
  cannot run here, with the reason in the feature text; `info` for doc pages
  with no runtime feature such as installation or FAQ).
- **Guard:** the `parity_map` CTest fails if a doc page or upstream app has
  no row, a row names a page or app that does not exist, or a pattern matches
  no registered test. `parity_report_unit` covers the rules.
- **Report:** `just parity` runs the suite and writes `build/parity.md` and
  `build/parity.json` (not committed). Each feature is pass, fail, not proven
  (a mapped test skipped or did not run), or no test. The header names the
  commit and hardware. `python3 site/build_parity.py --report
  build/parity.json` puts that run on the website.

## Report parity

Run `just parity` on the hardware in question and read `build/parity.md`.
Quote its header (commit, GPU, ROCm) with any result. A report from another
commit or machine says nothing about this one. Do not copy results into any
tracked file.

## Keep the map complete

1. Check it against a configured build:

   ```bash
   python3 tools/parity/report.py --build build --check
   ```

   Every error names the doc page, app or pattern to fix.

2. A new upstream app (submodule bump) fails the check until it has a row.
   Point `tests` at the app's acceptance CTest, or leave it empty.

3. For a new DeepStream version, dump the public docs (cache only, never
   commit it) and regenerate the page list from any cached page's sidebar:

   ```bash
   .grok/skills/deepstream-parity/scripts/dump-deepstream-docs.sh --version <ver> --tag v<ver>.0
   python3 -I .grok/skills/deepstream-parity/scripts/docs_toc.py \
     ~/.cache/mainstream/deepstream-docs/<ver>/nvidia-text/DS_plugin_Intro.html <ver> \
     > tests/parity/ds-docs-<ver>.tsv
   ```

   Point `DOCS` and `DOCS_URL` in `tools/parity/report.py` at the new
   version, then add a row for every page the check reports. Add a section
   row (`docs:<page>#<section title>`, titles from the page's sidebar) when a
   page documents several features that need separate tests, such as
   nvinfer cluster modes, low-level trackers or broker adapters.

   Forbidden fetches: `deepstream-binaries-*.deb`, full SDK debs, NGC
   containers, closed `.so` files, anything in `docs/audit/CLOSED-SET.md`.
   GitHub `NVIDIA/DeepStream` docs are CC-BY-4.0 and the source is Apache-2.0.
   `docs.nvidia.com` site terms are unverified: commit page names and titles
   only, and quote short facts with the URL.

Use `out` only when the feature cannot run on this hardware (for example
NVLink or a RealSense camera), and say why in the feature text. Do not
implement missing features in the same turn unless the user asked. Do not
edit `includes/` or the two seam headers.
