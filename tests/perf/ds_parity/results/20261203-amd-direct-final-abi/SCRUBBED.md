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
| `evidence.tar.zst` | `76bea1e7914dcc4a7425253b90d4ec5ed0861157d41c2116b6a2bd9979ae4d4d` | `3919e0d94bc7f55bffa53056578c57aa0b8512d44b4ab3ea1b23191cd5eb571b` | 43 of 138 |

Files beside the archives whose contents were updated:

- `ARCHIVE.json`
- `AUDIT.json`
- `FILES.json`
