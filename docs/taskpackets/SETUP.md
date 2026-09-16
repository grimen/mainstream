# Fleet Setup — Herdr + GitHub (per spec §15.3)

**Date:** 2026-09-17 · Concrete configuration for the §11.1 parallel plan using the §15 model/budget lanes.

## 1. Prerequisites

```bash
# Fleet runtime (Mac + AMD box)
curl -fsSL https://herdr.dev/install.sh | sh        # or: brew install herdr
herdr integration install claude                    # Claude Code (Max plan) — session resume
herdr integration install codex                     # Codex (ChatGPT Pro) — session resume

# Agent CLIs
claude    ← Claude Max subscription auth
codex     ← ChatGPT Pro auth
opencode  ← two profiles: GLM Coding Max, Kimi plan (Anthropic-compatible endpoints:
             set base_url + api_key per profile in opencode config)

# GitHub side
gh auth login
# Repo settings: Issues on; CODEOWNERS per packet ownership;
# branch protection: require the 4 CI gates (units, linker-oracle, boundary-guard, review label)
```

## 2. Two-machine layout (Herdr ≥ 0.9)

```bash
# on Mac — add the AMD box (assumes ~/.ssh/config host "amdb")
herdr machine add amdb --label "AMD box"
herdr               # sidebar shows Local + AMD box; blocked agents on amdb visible from Mac
# automation caveat (until Herdr Cloud): scripts must run ON the machine owning the agents —
# Tier-0 spawn script runs on the Mac; S/B-wave spawn runs on amdb over SSH.
```

## 3. Packet → lane map (drives spawn-packet)

| Packet | Agent kind | Worktree branch |
|---|---|---|
| A0, A1, A4, A6, A10 | `opencode` (GLM profile) | `packet/a0` … `packet/a10` |
| A2, A5, A9 | `kimi` (or opencode Kimi profile) | `packet/a2` … |
| A3 | `codex` | `packet/a3` |
| A7, S, B1, B3 | `claude` | `packet/a7` … |
| A8 | `claude` — **persistent pane, never a spawned card** | main checkout |

## 4. `spawn-packet` script (repo `tools/fleet/spawn-packet`)

```bash
#!/bin/sh
set -e
id="$1"                                  # e.g. A1
repo=${REPO:-$PWD}
packet=$(ls docs/taskpackets/${id}-*.md | head -1)
kind=$(jq -r --arg id "${id%%[0-9]*}" '."\($id)"' <<'JSON'
{"A":"opencode","B":"claude","S":"claude"}' JSON' 2>/dev/null || echo opencode)
# (real version: explicit table lookup; GLM vs Kimi vs codex lanes per §15.1 map)

stamp=$(date +%Y%m%d-%H%M%S)
created=$(herdr worktree create --cwd "$repo" --branch "packet/$(echo $id | tr 'A-Z' 'a-z')" \
          --label "$id" --no-focus)
pane=$(printf '%s\n' "$created" | jq -r '.result.root_pane.pane_id')
herdr agent start "pkt-$(echo $id | tr 'A-Z' 'a-z')" --kind "$kind" --pane "$pane"
herdr agent prompt "pkt-$(echo $id | tr 'A-Z' 'a-z')" \
  "You are working packet $id. Read $packet and follow it exactly. \
   Ownership, contract, verification gate, and forbidden actions are defined there. \
   Open a PR against main when the gate passes." --wait --timeout 3600000
```

Usage: `spawn-packet A1` → worktree + branch + lane agent + packet-as-prompt, hands-off until `blocked`/`done`.

## 5. Optional done→PR plugin (repo `tools/fleet/herdr-plugin`)

`herdr-plugin.toml` sketch:

```toml
[plugin]
name = "packet-pr"
version = "0.1.0"
[events]
agent_done = "packet-pr.sh"     # read agent name → map to packet dir → gh pr create \
                                # --base main --head packet/<id> ; CI gates then decide
```

**Hard rule:** the plugin opens PRs only. It never merges, rebases, or approves — merges are A8 + required checks, per §11.1 rule 2/§15.3.

## 6. Guardrails recap

- Sidebar states are triage heuristics; **CI gates are the referee** (`agent explain <name>` when a state looks wrong).
- A8 pane is always-on in the main checkout (Claude lane) — it uses `herdr agent prompt/wait` to drive packets; it does not receive spawned prompts.
- No two spawned packets share a lane session; worktree-per-packet keeps ownership physical.
- If a visual backlog is wanted later: vibe-kanban can sit above Herdr (worktree-compatible); not required at this packet count.

## 7. GitHub Issues flow (queue → PR → auto-close)

```
issue #N (packet)                ← created 2026-09-17, labeled lane/wave/blocked
  │ spawn-packet A1  →  self-assign "@me" + "▶ started" comment + worktree packet/a1
  ▼
branch packet/a1  ──commits──►  PR → main(integration/v0.1)  [body: "Closes #N"]
  │                                │
  │                CI gates (units/linker-oracle/boundary) + cross-family review
  ▼                                ▼
merge (squash → integration/v0.1)  → issue #N AUTO-CLOSES
                                     integration → main fast-forwarded by A8
```

Rules that make it work:
1. **One issue per packet, one PR per issue** — `Closes #N` in the PR body is mandatory (template enforces); squash-merge keeps one atomic commit per packet = replayable history (PORTING-REBASE).
2. **Status lives on GitHub, not in chat:** assigned = in-progress; linked-PR badge = in-review; A8's merge is the only "done". Optional: GitHub Projects board over `packet`+wave labels if you want columns.
3. **Blockers spawn issues**, not comments-in-place: blocked packet agent opens a new issue labeled `a8` (contract questions) or referencing the blocking packet; unblock by commenting + removing `blocked` label.
4. **Agents comment on their issue** at start/PR-up (spawn-packet does this automatically); humans/A8 skim the issue list as the daily digest.
5. Packet→issue map is encoded in `tools/fleet/spawn-packet.sh` (A0=#1 … B6=#19).
