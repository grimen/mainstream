---
name: github-project-sync
description: >
  Sync this repo's GitHub issues onto Projects V2 board users/grimen/projects/4
  and set Status, Priority, and Size from labels, assignees, and Effort. Use when
  the user says "update the board", "sync project", "add issues to the project",
  "refresh project status/priority", or runs /github-project-sync.
---

# GitHub project sync (mainstream)

Repo-local skill. Canonical files live in `skills/github-project-sync/`.
Relative symlinks (or `.claude/skills` → `../skills`) make Grok, Claude Code,
Codex, and OpenCode load the same copy.

## Do this

1. Confirm `gh auth status` lists `project` (and ideally `read:project`). If not:
   `gh auth refresh -h github.com -s read:project,project` and have the user
   finish the device login. Do not invent a PAT.
2. Run this skill's script from the repo (or any worktree):

```bash
python3 skills/github-project-sync/scripts/sync_github_project.py \
  --in-flight <comma issue numbers currently being implemented>
```

Project `grimen/4` comes from `.grok/github-project.yml`. Override with
`--project owner/N` or `GITHUB_PROJECT`. `--dry-run` prints the plan. `--all`
adds every issue, not just labeled ones. `--in-flight` marks those open issues
**In progress** (and their parent epics).

3. Report counts by Status and https://github.com/users/grimen/projects/4.
   Do not close issues.

## What the script sets

| Status | When |
|---|---|
| Done | issue closed |
| In progress | open + assignees, or listed in `--in-flight` |
| Ready | open P0/P1/P2, or `gate` / listed gate issues |
| Backlog | open P3, title `(later)`, or unlabeled open |

- **Priority** from labels `P0`–`P3` (creates a `P3` option if the field has P0–P2).
- **Size** from `**Effort:** S\|M\|L\|XL` in the body (stories only).
- **Epics** (`label:epic`): Status/Priority from GitHub sub-issues, else `#N` mentions in the body. Highest **open** child wins.

Include set is `.grok/github-project.yml` (`include_labels`, `include_issues`,
`gate_issues`). Open issues titled `continuous` stay In progress.
