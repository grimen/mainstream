# Tracker 3D fixture and evidence contract

`manifest.json` pins the unmodified tracker-3d README, application and tracker
configs, camera calibration, and shipped 1920x1080 HEVC clip. It also records
the clip's 603 frames, 30/1 frame rate, 20.1-second duration, byte size, seed,
and the structural numeric rules fixed before runtime output is inspected.
The four oracle fixture hashes and every configured model, engine, and label identity are
also pinned; a hardware lane must supply model hashes without this CPU lane
opening or executing those model files.

The oracle consumes the extended comma-separated `track_dump_0.txt` format
documented by the upstream sample. A satisfying trace has at least one ID in
three distinct frames. Every accepted record contains finite world and image
foot positions and at least three convex-hull x/y pairs. The negative fixtures
separately prove rejection of 2D-only records, ephemeral IDs, and non-finite 3D
coordinates. These fixtures are contract examples, not runtime goldens.

The CPU suite only hashes and parses open files. It does not launch
`deepstream-app`, load models or plugins, or access GPU, VA, HIP, MIGraphX,
CUDA-shim, DMABUF, or device paths.

`acceptance-blockers.json` records three contradictions in the unmodified AMD
path: convex-hull output is disabled, runtime/model/camera paths are fixed under
`/opt/nvidia`, and NvDCF_VPI selects CUDA plus VPI crop scaling. A trusted
fresh-run EOS observer is also absent. Hardware acceptance therefore fails
closed even after opt-in; this draft does not claim the packet is runnable.

The path-bound provenance contract is ready for a future owner-provided
observer. It derives model and tracker-library paths from the pinned config,
hashes the actual app, observer, sample inputs, models, library, and track dump,
requires the exact argv and working directory, records device identity, caps,
and memory type, and requires track output created inside the observed start/end interval. CPU mutation tests reject forged app,
model, plugin and config hashes, a different command, a stale output, and a file
changed after attestation. A hand-authored trace/provenance pair cannot pass
while the owner blockers and missing observer remain unresolved.
