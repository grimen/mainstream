# issue-905 — UCX server NVMM negotiation

Owner: issue #905. Class B: upstream runtime source change.

The stock mode-2 UCX server requires `memory:NVMM` on its source caps.
`src/libs/gstelements/nvdsucx/gstnvdsucx.c` previously advertised that feature
only when the CPU compatibility alias was enabled, so the AMD VA decode path
could not negotiate. Server sources now use the DeepStream feature only when
the downstream rejects the original caps, preserving host-memory consumers.
The actual surface ownership is unchanged. The in-file notice records this
issue. The stock UCX app checks video frames, serialized metadata, and both
process exit codes after loopback transport.
