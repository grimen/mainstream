# Body pose 3D CPU draft

The verifier requires a real unchanged `deepstream-bodypose-3d` run with EOS, one tracked person carrying 34 finite 3D keypoints, an overlay with a skeleton segment, parsed saved JSON and file or memory broker pose records matching the sampled tracked person and 34×4 pose values within 0.0001, and a stable ID across at least three distinct frames. Detections alone fail. `test_contract.py` exercises both passing evidence and failure boundaries without executing a device path.

`tests/fixtures/bodypose_3d/make_clip.py` regenerates the pinned 12-frame stylized H.264 person clip. The clip is deterministic input, not evidence that PeopleNet detects the person or that BodyPose3DNet classifies it. The manifest leaves both model hashes unset until approved model inputs and a real capture probe exist. `run_acceptance.py` reports a named default SKIP; with `BODYPOSE_3D_ENABLE_AMD=1`, it fails before launching anything. An owner must add the real app/probe and resolve the message-payload source collision (see `tests/apps/bodypose_payload_schema`).

The local Ninja target compiles the unchanged BodyPose3DNet input-layer C++ source against declaration-only test headers. It is a CPU compile check, not a substitute for building or running the full app. The full app also requires Eigen on this host.

A0 registration handoff: `add_subdirectory(apps/bodypose_3d)` in `tests/CMakeLists.txt`. This packet leaves that shared file untouched. Exact deferred AMD commands are in `docs/taskpackets/464-bodypose-3d.md`.
