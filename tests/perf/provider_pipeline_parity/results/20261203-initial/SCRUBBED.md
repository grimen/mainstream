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
| `initial-evidence.tar.zst` | `7d3e8cbbe3a28dc1b020365b1f9c3d062db1cd53c59f008add8a065b9affd9b2` | `98fd8774bc0686e75be153bc3dfdf5164b9685e578b3ab0ecdeb6e0e72c94539` | 114 of 177 |

Files beside the archives whose contents were updated:

- `AUDIT.json`
- `FILES.json`
