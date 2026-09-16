#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# spawn-packet — Herdr fleet launcher (spec §15.3, SETUP.md §4)
# Usage: spawn-packet A1 [prompt-file]
set -e
id="$1"; [ -n "$id" ] || { echo "usage: spawn-packet <A1|B1|S|...>" >&2; exit 2; }
repo=${REPO:-$PWD}
lower=$(echo "$id" | tr 'A-Z' 'a-z')
packet=$(ls docs/taskpackets/${id}-*.md 2>/dev/null | head -1)
[ -n "$packet" ] || { echo "no packet for $id in docs/taskpackets/" >&2; exit 2; }

# lane map (spec §15.1) — edit as lanes change
case "$id" in
  A0|A1|A4|A6|A10) kind="opencode" ;;   # GLM profile
  A2|A5|A9|A11)    kind="kimi" ;;
  A3)              kind="codex" ;;
  A7|S|B1|B3)      kind="claude" ;;
  *)               kind="opencode" ;;
esac

created=$(herdr worktree create --cwd "$repo" --branch "packet/$lower" --label "$id" --no-focus)
pane=$(printf '%s\n' "$created" | jq -r '.result.root_pane.pane_id')
herdr agent start "pkt-$lower" --kind "$kind" --pane "$pane"
herdr agent prompt "pkt-$lower" \
  "You are working packet $id. Read $packet and follow it exactly: ownership, contract, verification gate, done-criteria, and forbidden actions are defined there. Open a PR against main when the gate passes. Do not touch files outside your ownership." \
  ${2:+"$2"} --wait --timeout 3600000
echo "spawned: pkt-$lower (kind=$kind, branch=packet/$lower, packet=$packet)"
