# Packet 915 — Savant GigE with Aravis fake cameras

Issue: https://github.com/grimen/mainstream/issues/915
Parent: #803

## Contract

Run canonical `samples/multiple_gige` with its two Aravis fake GigE Vision cameras, real raw-RGBA and HEVC source-adapter paths, and the Always-On-RTSP sink against Mainstream on the RX 7900 XT. No physical cameras, application edits, fake Python modules, process hooks, or EOS-only acceptance.

## Ownership

- `docs/taskpackets/915-savant-gige-fake-cameras.md`
- `docs/parity/SAVANT-APPS.md` (#915 evidence only)
- `tests/apps/issue_915/**`
- `tests/apps/issue_911/run_acceptance.py` (GigE dispatch only)
- `tests/apps/issue_911/test_source_contract.py` (GigE launcher registration)
- `tests/fixtures/issue_911/catalog.json` (#915 entry only)

## Verification

- Run both Aravis fake cameras and both stock source adapters.
- Produce independent `gige-raw` and `gige-encoded` RTSP outputs.
- Probe codec/dimensions and decode eight frames from each output.
- Run source/oracle checks, lint, and boundary locally on AMD.

## Done

Both stock paths produce independently decodable output, the branch contains only owned changes, and the PR contains `Closes #915` and `Refs #55`.
