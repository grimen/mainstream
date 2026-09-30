# Packet #668 — Unblock unmodified tracker-3d AMD acceptance

Issue: https://github.com/grimen/mainstream/issues/668
Parent acceptance: #467; tracker dependency: #366.

## Ownership and prerequisites

Own tests/apps/issue_668/** for a trusted launcher, environment/path mapping, provenance observer, and CPU contract tests. Coordinate integration with #467's harness owner. The shipped deepstream-tracker-3d app and configs, including config_tracker_NvDCF_accuracy_3D.yml and deepstream_app_source1_3d_tracking.txt, are read-only inputs and must be hash-bound. src/libs/tracker/** belongs to the tracker owner under CODEOWNERS; request that owner's reviewed implementation if the selected CUDA/VPI mode or convex-hull output cannot be mapped by the existing AMD tracker. Do not edit it from this packet.

The shipped tracker config sets outputConvexHull: 0, visualTrackerType: 2 (NvDCF_VPI), vpiBackend4DcfTracker: 1 (CUDA), and NVIDIA absolute paths for the tracker library, calibration, ReID, and pose assets. These are hard blockers until a reviewed mapping can resolve them while keeping the input files unchanged.

## Contract

Provide a documented runtime/build mapping that launches the exact shipped app/config bytes and resolves the tracker library, calibration, and pinned models to actual mainstream AMD implementations. The mapping must disclose each resolved path and SHA-256, reject accidental resolution to NVIDIA binaries, and fail if a required file or ABI is absent. A wrapper may set environment or filesystem mapping only when the app consumes the same configuration bytes; it must not rewrite the config or silently switch tracker modes. If outputConvexHull: 0 prevents real convex-hull metadata, obtain a tracker-owner or A8 contract fix rather than synthesize points.

The observer must start with an empty unique output directory, execute the exact command, capture direct EOS/error and exit status, record device/backend and caps/memory identity, bind app/config/plugin/model/clip by path and hash, and attest a newly created track_dump_0.txt from that same process. Feed direct finite convex-hull points and track identities to #467's verifier. Missing hulls, stale dumps, CUDA/VPI fallback, mismatched paths, absent EOS, or operator-authored identity strings fail closed.

## Tests first and local gate

Before writing the launcher, derive CPU tests from the shipped config and #467 contract: all four known blockers are detected, missing path/hash is rejected, dump predating the run is rejected, wrong process/output directory is rejected, non-finite/empty hull fails, and a fresh provenance-complete record passes the parser. Tests must not mirror launcher internals. Run local CPU tests, lint/formatting, and boundary guard; document exact commands/results in the implementation PR.

The opt-in AMD gate resolves the real tracker and pinned assets, runs the unchanged config, proves EOS and a fresh dump, observes finite hull points, then feeds #467's verifier. Missing tracker-owner support or models is an explicit blocked prerequisite, never a green skip. Defer GPU execution while #448 owns the device.

## Done and forbidden actions

Done when the reviewed AMD mapping and tracker support satisfy every shipped-config requirement and #467 accepts fresh real-run evidence. Open a draft implementation PR with Closes #668 and Refs #55. Leave #467 open until its full acceptance and independent review.

Do not edit the shipped app/config, src/libs/tracker, frozen headers, or closed-set code from this packet. Do not inject hand-authored trace/evidence pairs, rewrite outputConvexHull to 1, switch VPI/CUDA to a different algorithm without owner-approved parity, or infer GPU success from CPU parser tests. If the immutable config is impossible to support, raise the exact contradiction to A8 and keep the implementation PR blocked.
