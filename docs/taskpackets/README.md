# Task packets

A task packet is a one-agent brief: inputs, file ownership, contract, verification
gate, done-criteria and forbidden actions. Give an agent its packet and nothing more.
`tools/fleet/spawn-packet.sh <id>` creates the worktree and starts an agent with the
packet as its prompt. The fleet setup is in [SETUP.md](SETUP.md).

Completed packets were removed from this directory. They remain in git history, and
each one is linked from its GitHub issue.

| Packet | Work | Issue |
|---|---|---|
| [A6](A6-goldens-harness.md) | Golden-metadata capture and diff against NVIDIA hardware | [#7](https://github.com/grimen/mainstream/issues/7) |
| [A8](A8-architect.md) | Architect and reviewer role (continuous) | — |

`spikes/` holds the compile-ready VA↔HIP interop spike programs. CI builds them.

Open work is the [GitHub issue list](https://github.com/grimen/mainstream/issues).
New packets go here, named `<issue>-<slug>.md`, and branches start from `main`.
