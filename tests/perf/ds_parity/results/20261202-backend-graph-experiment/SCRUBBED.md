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
| `raw-evidence.tar.gz` | `a851a0e06147da3e9e68ed868a85c698223fe9b09fe836d614439e15eb0ca03b` | `a680b976504f842a8ef31f91290bddcc856757870889e8adccb948f27879fcd9` | 2 of 4 |
