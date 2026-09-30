# Packet #659 — BodyPose3D payload/schema collision and capture

Issue: https://github.com/grimen/mainstream/issues/659
Parent acceptance: #464.

## Ownership and inputs

Own only src/apps/reference_apps/deepstream-bodypose-3d/sources/deepstream-sdk/eventmsg_payload.cpp, tests/apps/issue_659/**, and the matching patches/ entry for any source change. Coordinate build registration and broker capture integration with #464's owner. Treat src/utils/nvmsgconv/deepstream_schema/deepstream_schema.h and includes/nvdsmeta_schema.h as open, read-only contract inputs. Pinned PeopleNet and BodyPose3DNet models plus the AMD runtime are separate prerequisites.

The payload source defines private NvDsJoint and NvDsJoints at lines 123/130, while the open schema header defines the same names. A compile against the public header currently collides. The #464 CPU harness intentionally did not edit the upstream payload or frozen includes.

## Contract

Resolve the naming collision in the payload source without changing the public schema types, ABI, serialized event fields, pose-joint meaning, or message ownership/lifetime. Prefer a private type rename/local namespace when it preserves the existing payload behavior. Provide a compile-only target against the repository's actual open schema header and a linkable payload object, with no shadow header or conditional exclusion of the real payload source.

Expose file and memory broker payload capture for #464 acceptance from the real sample path. Evidence must bind each payload to source/frame/object identity, pose joints, generated message bytes, command/process, EOS/error, backend, and pinned artifacts by path/hash. Demonstrate that file and memory paths represent the same payload contract. Malformed or missing joints, non-finite coordinates, stale captures, and absent EOS fail closed.

## Tests first and local gate

Before editing source, add a regression compile test that includes the actual open schema and compiles eventmsg_payload.cpp; it must fail on the current collision and pass after the minimal fix. Add CPU payload tests from the public schema: valid pose joints, wrong count/type, missing joint, non-finite coordinate, file/memory mismatch, and stale or hand-authored evidence. Run the local compile/link target, CPU tests, formatting/lint, and boundary guard; record commands/results in the implementation PR.

The opt-in AMD gate launches the real #464 sample with pinned models, captures both broker forms from one fresh run, verifies pose payload and EOS, and feeds #464's acceptance. Missing model/runtime prerequisites are explicit failures/blockers, not green skips. Defer GPU execution while #448 owns the device.

## Done and forbidden actions

Done when the actual payload source compiles against open headers, file/memory capture is fresh and equivalent, and #464's real AMD verifier accepts the run. Open a draft implementation PR with Closes #659 and Refs #55; leave #464 open until its complete acceptance.

Do not edit includes/, either frozen seam header, the open schema header, closed-set code, or #464-owned harness without coordination. Do not create a shadow NvDsJoint definition or compile only the input-layer source as proof of this issue. Any edit to the upstream payload file requires an in-file change notice and a patches/ entry documenting the precise delta.
