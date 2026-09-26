# Packet 567 — incremental additive lint scope

Issue: https://github.com/grimen/mainstream/issues/567
Branch: `packet/567` from `integration/v0.1`.

## Ownership

- `tools/lint.sh` (A0/A8 build-system review)
- `tests/tools/test_lint_scope.sh`
- This packet document

## Contract

The local lint and format commands act on C, Python, shell, and Nix files
changed by the current packet relative to `integration/v0.1`, including staged,
unstaged, and untracked files. They must not scan unchanged historical files.

For C-family files, the mainstream contributor header identifies additive
source; a file carrying an NVIDIA copyright remains upstream even if it also
has a contributor change notice. NVIDIA-origin files and frozen seam headers must never reach
clang-format. Changed additive source must still fail lint when malformed.
Formatting may modify only selected additive files. The gate must explain how
it chose the base ref and fail clearly if it cannot establish one.

## Verification

1. Run `tests/tools/test_lint_scope.sh` against the original script and observe
   the contract failure before implementation.
2. Run the contract test after implementation, then `nix develop --command just
   lint` and `nix develop --command just fmt` in a disposable copy if necessary.
3. Confirm no NVIDIA file or frozen seam header was modified; run shell syntax,
   ShellCheck, and `git diff --check`.

## Done criteria

The lint command passes for this packet, fails for a deliberately malformed
changed additive file, and neither lint nor format passes NVIDIA-origin or
unchanged baseline files to a formatter. Open a PR against `integration/v0.1`
with `Closes #567` and `Refs #55`.

## Forbidden

Do not edit NVIDIA source, frozen headers, or other packets' implementation
trees. Do not broadly reformat the source tree.
