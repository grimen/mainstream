#471 — transfer-learning app: CPU contract, then AMD acceptance

**Issue:** grimen/mainstream#471 · **Dependency:** #429 (clean-room
`libnvds_batch_jpegenc`, closed as an issue; verify its current build and ABI before
claiming this app works) · **Epic:** #55 · **Base:** `integration/v0.1`.

## Ownership and boundary

Own `tests/apps/issue_471/` (including generated test fixtures and the app
build adapter) and, only if absolutely needed, the Apache-2.0 source at
`src/apps/sample_apps/deepstream-transfer-learning-app/`. The desired result is
to build and run that app **unmodified**, using the shared `deepstream-app`
sources and mainstream's open libraries. Give A0 the one-line
`add_subdirectory(apps/issue_471)` handoff for `tests/CMakeLists.txt`; do not edit
that shared file in this packet. Do not edit `src/apps/sample_apps/deepstream-app/`,
the #429 encoder, build-system files, frozen headers, seam headers, or anything
from `docs/audit/CLOSED-SET.md`.

If an app source change proves necessary, first show a failing contract test and
get the owner boundary resolved. Then put an in-file change notice on every
changed upstream file and record the delta under `patches/`. Do not use NVIDIA
EULA binaries as references. Allowed contract evidence is the open app source,
its README/configs, public `includes/nvds_obj_encode.h`, and #471/#429.

## Observable contract

The app is invoked with `-c <config>` and runs the config-driven
`deepstream-app` source → `nvinfer` → tracker → OSD/tiler → sink path. Its
post-PGIE probe uses `NvDsBatchMeta`, `NvDsFrameMeta`, `NvDsObjectMeta`, and the
object encoder's `nvds_obj_enc_create_context/process/finish/destroy_context`
API. `nvds_obj_enc_process` is called with `saveImg=TRUE`,
`attachUsrMeta=FALSE`, `quality=80`, and `isFrame=1` for a full frame. The
configured output directory must exist; the app creates `images/`,
`images_cropped/`, `labels/`, `metadata.json`, and `metadata.csv` under it.
The output files must be useful retraining data, not merely nonempty paths.

The open source currently defines these exact selection boundaries; assert
them rather than inferring them from generated files:

| Rule | Boundary to exercise |
|---|---|
| Frame eligibility | At least one object has `min-confidence < confidence < max-confidence` **and** `width > min-box-width` **and** `height > min-box-height`. Equality at either confidence or size limit does not qualify. The README calls size minima inclusive; this differs from the open implementation and needs an explicit test/review finding, not a silent change. |
| Records after a frame qualifies | Objects with `confidence > min-confidence` and both size tests true are recorded. This includes objects at/above `max-confidence` if another object qualified the frame. Record `within_confidence=false` for those objects. Below/equal minimum objects are excluded. |
| Per-source save interval | The first eligible frame can be saved. Each subsequent save needs `now > last_save + selected_interval` (strictly later; equality does not pass). A frame with no eligible object does not advance the save time. Sources have separate save clocks. |
| Local-time CSV rules | Read rows after the header, top to bottom. The first matching rule wins. Begin minute is inclusive; end minute is exclusive. A rule whose end is no later than its begin spans midnight. Outside a rule, use `second-to-skip-interval`. Test overlap priority, start/end instants, midnight crossing, and default interval with a controlled test clock and timezone. |
| Image switches | With both switches enabled, save one full-frame JPEG per selected source/frame and one crop JPEG per recorded object. With either switch disabled, its corresponding JPEGs and metadata paths are absent/empty while the other output is still checked. Do not infer successful encoding from `save_image` returning true: validate the files after `nvds_obj_enc_finish`. |

`metadata.json` and `metadata.csv` carry class, confidence,
`within_confidence`, frame number, image paths, timestamp, box, source URI and
source index. Each `labels/<full-frame-stem>.txt` is a KITTI-style label file
for the recorded objects in that frame. The JSON keys, CSV rows, KITTI labels,
and saved JPEG paths must correspond to the **same** source/frame/object set.
Parse content, check bounding boxes/class/confidence against the injected
detector metadata, and decode every referenced JPEG (dimensions and crop
pixels as appropriate). Do not accept a count-only oracle, stale files from a
previous run, or a JSON path with no matching image. Preserve the upstream
JSON field spelling when validating the unmodified app; file-format cleanup is
a separate reviewed change.

## Tests first — CPU gate

Write the assertions and mutation cases before any app/build adapter work.
Use a temporary, empty output directory per test and deterministic metadata
fixtures with at least two source IDs, distinct object IDs/classes/boxes,
confidence values exactly on and on either side of both limits, and box sizes
exactly on and above each minimum. Keep the expected outcomes in an
independently authored table based on the contract above, not on the code
under test. Test no-eligible-frame, two objects on one eligible frame (one
above maximum), interval equality, just-after interval, overlapping local-time
rules, midnight, and disabled image switches. Mutation checks must fail on a
missing/corrupt JPEG, a missing KITTI row, a mismatched JSON/CSV record, a
wrong source/frame path, and an extra capture inside the interval.

For the metadata/oracle tests, use a small test-only writer or fixture tree;
do not execute a GPU plugin. For time-rule behavior, compile the unchanged open
`capture_time_rules.cpp` into a CPU harness with a test-controlled wall clock
and timezone; document the clock technique and avoid relying on a particular
minute of the host day. If the unchanged source cannot be clock-controlled,
keep the pure oracle test and mark the direct boundary harness as a specific
gap for review rather than claiming it passed. Compile-check unchanged app
sources and resolve open-library symbols where the CPU toolchain permits.
Run local units, `just gates` (including linker-oracle/boundary-guard), and
`just fmt`/`just lint` on additive paths. Do not wait for GitHub Actions.

Fixture provenance goes in `tests/apps/issue_471/README.md`: generator command,
seed, clip dimensions/frame count, hashes, detector metadata table, config
overrides, timezone, expected outputs, and every model/plugin artifact hash.
Generate a short synthetic clip locally; use an open model or deterministic
test inference fixture with a known low-confidence detection. Do not use the
shipped `/opt/nvidia/...` media/model paths or opaque EULA artifacts. The
runtime test must pin the exact open encoder, model, and plugin bytes before
launch and fail closed when any pin is absent or mismatched.

## Deferred AMD acceptance

Register a named CTest case, for example `issue_471_amd_transfer_learning`.
In the default CPU-only pass it reports **SKIP** if the GPU slot or verified
#429 encoder/runtime dependency is unavailable. In explicit required mode
(`MAINSTREAM_REQUIRE_AMD=1`, or an equivalently named documented switch),
missing device, encoder, model, plugin, or fixture pins are **failures**, never
SKIPs. When #448 releases the GPU, use the AMD host path
to verify `/dev/kfd`, `/dev/dri/renderD128`, and `rocminfo`, then run the
packet's build and named CTest through that same path (a sandbox-hidden device
is not a hardware failure). Configure the unchanged app against mainstream's
open `libnvds_batch_jpegenc`, use the generated clip and pinned detector, run
to EOS, and assert the JPEG/JSON/CSV/KITTI relationships and exact rule-driven
counts from the independent fixture table. Check both full-frame and crop
modes. Record the exact command, tested commit, device, dependency pins, test
output, and any real skip/blocker in the draft PR.

Suggested local gate shape after A0 registration:

```sh
cmake -B build -S src
cmake --build build
ctest --test-dir build --output-on-failure -j1 -R issue_471
just gates
```

The AMD case remains a named skip in the default CPU pass until the runtime
prerequisites and GPU slot are ready. Required mode must fail closed; no agent
on this CPU pass should probe or consume the GPU.

## Done and PR state

Publish the **implementation draft PR** to `integration/v0.1` with
`Closes #471` and `Refs #55` in its body. This taskpacket-only draft PR uses
`Refs #471` and `Refs #55` because it does not implement the app. Keep #471
open/incomplete until AMD acceptance and the implementation PR's merge. The
app ticket is done only when the unmodified source builds, the AMD run reaches
EOS, the content oracle passes on clean output, local gates pass, and the
issue/PR/board are synchronized. No local-only result counts as delivery. Do
not claim GPU acceptance from CPU fixtures or successful compilation alone.
