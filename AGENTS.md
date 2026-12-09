<!-- mainstream patch 0001: replaced upstream agent guidance with project guidance.
     NVIDIA's original preserved at AGENTS.nvidia.md. See patches/0001-agent-guidance.patch -->

# mainstream — agent guide (read first, always)

**What:** hardware-neutral DeepStream-compatible runtime (fork of NVIDIA's Apache-2.0
DeepStream 9.1 sources + portable backends: VA-API/DMABUF, HIP, MIGraphX).
**Status:** pre-1.0; pull requests target `main`. Parity is measured, not recorded: `just parity` (map in `tests/parity/features.tsv`).

## Your session rules

1. **Work ONLY your packet.** `docs/taskpackets/<ID>-*.md` is your entire brief:
   ownership tree, contract, verification gate, done-criteria, forbidden actions.
   Do not read other packets. Do not touch files outside your ownership (CODEOWNERS).
2. **The issue:** your packet has a GitHub issue — self-assign
   (`gh issue edit <N> --add-assignee "@me"`), post a comment when you start and
   when your PR is up. Your PR body MUST contain `Closes #<N>`. On **every**
   state change (start, PR open, merge, close, blocked), keep the GitHub issue,
   the PR, and Projects V2 [users/grimen/projects/4](https://github.com/users/grimen/projects/4)
   in sync. Use `skills/github-project-sync` (`/github-project-sync`). Open the
   pull request against `main`. `main` is the default branch, so a squash-merge
   whose body contains `Closes #<N>` closes that issue. Still set project 4
   Status to Done. `Refs #55` must not close #55.
3. **Branch/worktree:** `packet/<id>` from `main`. One packet per
   worktree — never work in the main checkout.
4. **Tests before implementation**, derived from the contract (header/docs/matrix
   row) — never mirrored from your code. Reviewers reject mirror-tests.
5. **Local tests are the referee (pre-1.0).** Run units / linker-oracle /
   boundary-guard on this machine (`just gates`, or cmake/ctest below). Do **not**
   watch, wait on, or require GitHub Actions (`cpu-ci` is not a merge bar before
   1.0). If it passes locally, ship the PR. Cross-family review still applies
   (generator ≠ reviewer). Style: `just fmt` / `just lint` (additive paths only —
   never NVIDIA trees). See `Justfile`.
6. **Never:** edit files in `includes/` or the two seam headers; link anything from
   `docs/audit/CLOSED-SET.md` into mainstream; modify upstream files without an
   in-file change notice + `patches/` entry; read/derive anything from EULA
   binaries: no disassembly, symbol or export tables, ABI probing, or behaviour
   adopted because NVIDIA's binary does it (clean-room inputs only: open headers,
   Apache call sites, public docs).
   **NVIDIA reference runs are allowed.** On an NVIDIA host, NVIDIA's DeepStream
   (closed libraries and its container included) may be run as a black box,
   through documented pipelines and API calls, to measure throughput, latency
   and resources and to report output differences. Commit only the measurements
   and their evidence. A difference from NVIDIA's output is reported; it never
   becomes the expected result of a mainstream test.
7. **Native dev loop:** `cmake -B build -S src && cmake --build build &&
   ctest --test-dir build --output-on-failure -j1` when `/dev/kfd` exists
   (`just test` does this). Host packages, including `gst-libav` (`avdec_h264`)
   and `python3-numpy`, come from `scripts/install-cpu-deps.sh`. The Nix shell
   provides the same GStreamer set; do not point `GST_PLUGIN_PATH` at a
   `/nix/store` path, and do not prepend `/usr/lib` to `LD_LIBRARY_PATH`.
   The bring-up mistakes (mixed Nix/host libc, VA import device id, HSA node
   map, `B4-RESULTS.md`) are in `docs/devshell-rocm.md`.
   Build HIP/VA/MIGraphX locally when the packet has a GPU path (this AMD box
   is the hardware lab). Do not treat GitHub runners as the test gate.
8. **GPU access check:** A sandboxed shell can hide `/dev/kfd` and
   `/dev/dri/renderD128` even while this host's AMD GPU works. Before reporting
   GPU hardware unavailable, run `ls -l /dev/kfd /dev/dri/renderD128` and
   `rocminfo` through the host or an approved unsandboxed command. If that
   probe sees the GPU, run the packet's relevant CTest cases through the same
   execution path. A missing device in the default sandbox alone is not a
   hardware blocker.

## Fast pointers

Spec `docs/SPEC.md` · boundary `docs/audit/CLOSED-SET.md` · meta model
`docs/research/contracts/META-MODEL.md` · ABI rules `docs/research/TEST-ABI-SPEC.md`
· review checklist `docs/research/REVIEW-CHECKLISTS.md` · ask-the-architect: open an
issue labeled `a8` — do not improvise contract questions.
Python app conformance: `skills/deepstream-python-apps` (RTX + Tailnet RX 7900 XT
hosts, project-local OpenCV/CuPy setup, clean host environment). Do not park
Python examples just because the login shell lacks these dependencies.
Board sync: `skills/github-project-sync` · project [users/grimen/projects/4](https://github.com/users/grimen/projects/4).
