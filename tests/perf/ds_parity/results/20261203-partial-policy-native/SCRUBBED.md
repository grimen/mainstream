# Evidence normalised after collection

The files in this directory were edited after the measurement run, to remove
identifiers of the machine account that collected them. Nothing else was changed.

- Home paths of the local account were rewritten to `/home/build`, and the
  owner and group names in the tar headers to `build`.
- GPU device UUIDs (`GPU-…`) were rewritten with every hex digit set to `0`.
- The lab host name was rewritten to `build-um890pro-omarchy`, also in member names.
- Every replacement has the same length as the text it replaces, in text and in
  binary files alike. File sizes, member order, all other member names, modes and
  modification times are unchanged.
- Recorded sha256 digests (and archive byte sizes) of the affected files were
  recomputed, in the manifests beside the archives and inside them.

A digest recorded here for a binary or log therefore identifies the normalised
copy in this archive, not the file as it was on the lab machine.

| Archive | Original sha256 | Normalised sha256 | Members changed |
|---|---|---|---|
| `evidence.tar.zst` | `95adda4c7432bcf140126673ae03371f682d1d628a1a0ef17d42c20ecc8eda94` | `041f36094ae7378390b165c7f69bd921dfe333bdf7488d05ce4fdcacfc66ed19` | 38 of 143 |

Files beside the archives whose contents were updated:

- `ARCHIVE.json`
- `AUDIT-SUMMARY.json`
- `FILES.json`
