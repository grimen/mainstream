# Seam patch series (Class-B changes — PORTING-REBASE §1)

Minimal edits to fork files live here as a numbered `git format-patch` series
(`NNNN-<topic>.patch`), generated from the `seams` branch, replayed at every
upstream release. Additive code (Class A) goes in src/libs, tools, docs —
never here. Build-system guards (Class C) are a single patch owned by A0/A8.
Series manifest with ownership/reason per patch: MANIFEST.md (created with
the first patch).
