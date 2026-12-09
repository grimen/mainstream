# Task packets

A task packet is a one-agent brief: inputs, file ownership, contract, verification
gate, done-criteria and forbidden actions. Give an agent its packet and nothing more.
`tools/fleet/spawn-packet.sh <id>` creates the worktree and starts an agent with the
packet as its prompt. The fleet setup is in [SETUP.md](SETUP.md).

Remove a packet once its issue closes. Completed packets stay in git history, and
each one is linked from its GitHub issue. Move any instructions that readers still
need, such as setup commands, into the README of the matching test directory first.

| Packet | Work | Issue |
|---|---|---|
| [A8](A8-architect.md) | Architect and reviewer role (continuous) | — |

`spikes/` holds the compile-ready VA↔HIP interop spike programs. CI builds them.

Open work is the [GitHub issue list](https://github.com/grimen/mainstream/issues).
New packets go here, named `<issue>-<slug>.md`, and branches start from `main`.
