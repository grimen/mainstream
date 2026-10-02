# Packet #647 — scoped-enum assertion in frozen ds3d header

**Issue:** #647 · **Parent acceptance:** #456 · **Base:** `integration/v0.1`
**Status:** The default arm of `dataTypeBytes` now asserts `t == static_cast<DataType>(-1)`. `-1` is outside the copied InferDataType order, so an unlisted value still aborts when assertions are enabled and returns 0 when `NDEBUG` is set. The unmodified can sample compiles without `-DNDEBUG`. Parent #456 still applies `-DNDEBUG` on its own branch; that workaround is not removed here. #456 stays open.

## Boundary and ownership

`includes/ds3d/common/func_utils.h` is frozen under CODEOWNERS and AGENTS.md says agents never edit `includes/`. This packet does **not** grant an ordinary packet owner permission to change it. A8 must decide and own any separately reviewed ABI/header-bump procedure before a header fix can land. The #456 app/sample, its packet tree, upstream sources, seam headers, and closed-set artifacts remain read-only. A packet owner may add only a narrowly scoped compile reproducer under a new `tests/abi/issue_647/` tree after confirming its CODEOWNER; build wiring is A0-owned.

## Contract and proposed resolution

The open `dataTypeBytes(ds3d::DataType)` switch currently reaches `assert(t)` in its default case. `DataType` is scoped, so C++ rejects conversion of `t` to `bool` even when the default case is never executed. The required outcome is that a debug build of the unchanged can-orientation sample compiles without `-DNDEBUG`, and valid enum values retain their expected byte sizes. A8 should choose an assertion that explicitly compares `t` with the invalid sentinel or another contractually valid predicate; the packet does not prescribe an unreviewed ABI change. Invalid enum behavior must remain intentional and documented.

## Verification gate, written before implementation

1. A syntax-only C++ reproducer includes the frozen header and calls `dataTypeBytes`; compile it **without** `-DNDEBUG` using the project-supported C++ standard. It must currently fail at the scoped-enum assertion, then pass after the A8-approved change.
2. A release/debug matrix checks known `DataType` byte widths and deliberate invalid-value handling. It must not make all assertions disappear through a build flag.
3. Remove #456's compile-only `-DNDEBUG` workaround only in that packet's ownership after the header fix lands. Rebuild the original sample in debug mode and run the relevant AMD acceptance. Do not claim completion from a syntax-only or CPU-only pass.

Run local CMake/CTest and boundary gates for any submitted code. The GPU gate is deferred until assigned and must follow the host probe rule if device availability is disputed.

## Done

A8's separate frozen-header change is reviewed and landed, the debug compile matrix passes without `-DNDEBUG`, the #456 workaround is removed through its owner, and its AMD gate passes. The eventual implementation PR uses `Closes #647` and `Refs #55`; this brief alone leaves #647 open. If A8 declines the header change, record that architecture decision on the issue and mark it blocked rather than silently accept `-DNDEBUG`.
