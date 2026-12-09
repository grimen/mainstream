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
| `evidence.tar.zst` | `b8d4144f67e19cde374b85bfd9a67e02af9f9f210fe8eca1f5a4d8b6f59b5454` | `b96383d0ef54c3088fc6ac5c93c2ac9fd1ec707829cb6aa7a5ca25a2c9b9e971` | 77 of 157 |

Files beside the archives whose contents were updated:

- `ARCHIVE.json`
- `FILES.json`
- `PROVENANCE.json`
