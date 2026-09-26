# Packet 562 — GStreamer muxer setup verification

Issue: https://github.com/grimen/mainstream/issues/562

## Ownership

- `scripts/install-cpu-deps.sh`
- `scripts/check-devshell.sh`
- `flake.nix`
- `Justfile`
- This packet brief

## Contract

The supported host installer already requests `gst-plugins-good` on Arch and
`gstreamer1.0-plugins-good` on Debian. After installation, it must verify the
runtime elements that local application and Service Maker tests need:
`mp4mux` and `matroskamux`. `--check`, the Nix shell check, and the pure Nix
CPU dependency check must require those same elements. The primary `just gates`
target must check host dependencies before running costly tests.

Mise is not configured in this repository; it does not install system GStreamer
packages. The existing Nix flake provides them only inside `nix develop`.

## Verification

1. Reproduce the current false positive: a host without the two muxers passes
   `install-cpu-deps.sh --check` once unrelated missing pkg-config entries are
   stubbed.
2. After the change, the same environment must fail and name both muxers.
3. With the verified local plugin directory in `GST_PLUGIN_PATH`, both muxer
   checks must pass.
4. Run shell syntax, ShellCheck, `just --dry-run gates`, and the local setup
   check. Run Nix formatting/evaluation when `nix` is available; otherwise
   report that limitation.

## Done criteria

The installer checks its result, all host/Nix verification paths require both
muxers, local checks pass, and a PR against `integration/v0.1` records any
remaining validation limit.

## Forbidden

Do not change NVIDIA source, frozen headers, runtime behavior, or unrelated
package lists. Do not make an ambient `/tmp` plugin directory a permanent
dependency.
