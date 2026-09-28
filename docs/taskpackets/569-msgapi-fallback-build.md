# Packet 569 — conditional nvmsgbroker fallback build

Issue: https://github.com/grimen/mainstream/issues/569
Branch: `packet/569` from `integration/v0.1`.

## Ownership

- `src/libs/nvmsgbroker/nvds_msgapi.c`
- This packet document

## Contract

The broker's `down` helper reports `NVDS_MSGAPI_EVT_SERVICE_DOWN` when a
requested transport is not compiled in. When every optional transport is
compiled in, no fallback is reachable and the helper must not trigger an
unused-function error under `-Wall -Wextra -Werror`.

Both all-enabled and fallback compiler configurations must build. Keep broker
behavior and public headers unchanged.

## Verification

1. Before implementation, compile `nvds_msgapi.c` with and without all optional
   transport macros using the project's warning flags. The all-enabled case
   must reproduce the unused-function failure.
2. After implementation, compile both cases, run the local build and
   `just gates`, and report any remaining non-broker failures.
3. Run `git diff --check`; do not modify source outside ownership.

## Done criteria

Both configurations compile, broker tests can run, and the full gate advances
past this build error. Open a PR against `integration/v0.1` with `Closes #569`
and `Refs #55`.

## Local result

The all-enabled object compile reproduced `-Werror=unused-function` before the
change. After the change, all-enabled, no-optional-transport, and one-missing-
transport object builds pass. The native host build reaches 100%; `nvmsgbroker`
CTest passes when loopback sockets are allowed. The full Nix build advances
past nvmsgbroker and then fails while linking host ROCm libraries against Nix
userspace; that is a separate environment issue. The full native CTest run was
stopped at a model test with a 600-second test timeout; earlier tests included
runtime failures outside this packet.
