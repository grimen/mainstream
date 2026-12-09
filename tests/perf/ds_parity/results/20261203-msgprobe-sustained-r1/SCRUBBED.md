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
| `pipeline-evidence.tar.zst` | `523e00e1cf6ca0e18ae3f07ae8fdfe1ad17e6507beba7912f6647f077ce991b5` | `fa72c759b45a7dbef60bc0dd6036044b05105b40d47a08676b7b9570d81cb471` | 93 of 428 |

Files beside the archives whose contents were updated:

- `ARCHIVE.json`
- `FILES.json`
