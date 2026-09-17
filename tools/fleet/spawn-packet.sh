#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
# spawn-packet — Herdr fleet launcher (spec §15.3, SETUP.md §4)
# Usage: spawn-packet A1 [prompt-file]
set -e
id="$1"; [ -n "$id" ] || { echo "usage: spawn-packet <A1|B1|S|...>" >&2; exit 2; }
repo=${REPO:-$PWD}
lower=$(printf '%s' "$id" | tr '[:upper:]' '[:lower:]')
packet=$(find docs/taskpackets -maxdepth 1 -name "${id}-*.md" | head -n 1)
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
# issue hookup: packet -> issue number (queue created 2026-09-17)
case "$id" in
  A0) n=1;; A1) n=2;; A2) n=3;; A3) n=4;; A4) n=5;; A5) n=6;; A6) n=7;; A7) n=8;;
  A8) n=9;; A9) n=10;; A10) n=11;; A11) n=12;; S) n=13;; B1) n=14;; B2) n=15;;
  B3) n=16;; B4) n=17;; B5) n=18;; B6) n=19;; *) n="";;
esac
if [ -n "$n" ] && command -v gh >/dev/null; then
  gh issue edit "$n" --repo grimen/mainstream --add-assignee "@me" >/dev/null 2>&1 || true
  gh issue comment "$n" --repo grimen/mainstream --body "▶ started: agent pkt-$lower (kind=$kind, branch packet/$lower)" >/dev/null 2>&1 || true
fi
echo "spawned: pkt-$lower (kind=$kind, branch=packet/$lower, packet=$packet, issue=#${n:-n/a})"
