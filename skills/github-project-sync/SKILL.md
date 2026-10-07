---
name: github-project-sync
description: >
  Keep GitHub issues, PRs, and Projects V2 board users/grimen/projects/4 in sync
  on every ticket state change (start work, open PR, merge, close, blocked).
  Also use when the user says "update the board", "sync project", "refresh
  project status/priority", or runs /github-project-sync.
---

# GitHub issue / PR / project tracker (mainstream)

Repo-local. Canonical files: `skills/github-project-sync/`. Grok, Claude, Codex,
and OpenCode load the same copy via relative symlinks.

**Do this on every packet state change.** Do not wait for the user to ask.
Do not close #55 unless they say so.

## State-change protocol

| Event | Issue | PR | Project Status |
|---|---|---|---|
| Start work | assign `@me`, `packet` label, start comment | — | **In progress** |
| PR opened | comment with PR URL | body has `Closes #<N>` and `Refs #55`; base `main` | **In review** |
| Squash-merged | confirm the issue closed (`main` is the default branch, so `Closes` auto-closes). If it stayed open, PATCH `state=closed`. Do not close #55. | merged | **Done** |
| Blocked | comment why | — | **Halted** |
| Parked / `Box=n` / P3 later | leave open | — | **Backlog** |

Then run the script so **epics** inherit Status/Priority from children:

```bash
python3 skills/github-project-sync/scripts/sync_github_project.py \
  --in-flight <open issues currently being implemented>
```

Single-issue override (after a start/PR/merge comment):

```bash
python3 skills/github-project-sync/scripts/sync_github_project.py \
  --issue <N> --status "In progress"
```

`--status` values: `Done`, `In progress`, `In review`, `Ready`, `Backlog`, `Halted`.

Project `grimen/4` comes from `.grok/github-project.yml`. Need `gh` scopes
`repo` + `read:project` + `project` (`gh auth refresh -h github.com -s read:project,project`
if GraphQL 404s). Do not invent a PAT.

`--dry-run` prints the plan. `--all` adds every issue, not just labeled ones.

## What a full sync sets

| Status | When (if `--status` omitted) |
|---|---|
| Done | issue closed |
| In progress | open + assignees, or `--in-flight`, and no open closing PR |
| In review | an open pull request lists this issue in `closingIssuesReferences`, or `--status` |
| Ready | open P0/P1/P2, or `gate` / `gate_issues` |
| Backlog | open P3, title `(later)`, unlabeled open |
| Halted | only via `--status` |

- **Priority** from labels `P0`–`P3`.
- **Size** from `**Effort:** S\|M\|L\|XL` in the body (stories only).
- **Epics** (`label:epic`): highest **open** child; Done when all children are closed.

Board: https://github.com/users/grimen/projects/4
