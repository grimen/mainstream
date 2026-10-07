#!/usr/bin/env python3
"""Sync GitHub issues onto a Projects V2 board (Status, Priority, Size).

Config (first match wins):
  1. --project owner/N | --project https://github.com/users/OWNER/projects/N
  2. env GITHUB_PROJECT=owner/N or a project URL
  3. <repo>/.grok/github-project.yml

gh token needs scopes: repo, read:project, project.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

STATUS_ALIASES = {
    "Done": ("Done", "Complete", "Completed", "Closed"),
    "In progress": ("In progress", "In Progress", "Doing", "Started"),
    "In review": ("In review", "In Review", "Review"),
    "Ready": ("Ready", "Todo", "To do", "To Do", "Open"),
    "Backlog": ("Backlog", "Icebox", "Later", "Parked"),
    "Halted": ("Halted", "Blocked", "On Hold"),
}
PRIORITY_ALIASES = {
    "P0": ("P0", "Urgent", "Critical"),
    "P1": ("P1", "High"),
    "P2": ("P2", "Medium"),
    "P3": ("P3", "Low"),
}
SIZE_ALIASES = {
    "XS": ("XS",),
    "S": ("S",),
    "M": ("M",),
    "L": ("L",),
    "XL": ("XL",),
}
DEFAULT_INCLUDE_LABELS = {
    "epic",
    "story",
    "parity",
    "P0",
    "P1",
    "P2",
    "P3",
}
PROCESS_LABELS = {"gate", "a8", "continuous"}


def run(cmd, input_obj=None, check=True):
    raw = json.dumps(input_obj) if input_obj is not None else None
    p = subprocess.run(cmd, input=raw, text=True, capture_output=True)
    if check and p.returncode != 0:
        raise RuntimeError(f"{' '.join(cmd)}\n{p.stderr}\n{p.stdout}")
    return p


def gh_json(cmd, input_obj=None):
    out = run(cmd, input_obj=input_obj).stdout
    return json.loads(out) if out.strip() else None


def load_yaml_map(path: Path) -> dict:
    if not path.is_file():
        return {}
    text = path.read_text(encoding="utf-8")
    try:
        import yaml  # type: ignore

        data = yaml.safe_load(text) or {}
        return data if isinstance(data, dict) else {}
    except Exception:
        data = {}
        for line in text.splitlines():
            line = line.split("#", 1)[0].strip()
            if not line or ":" not in line:
                continue
            k, v = line.split(":", 1)
            k, v = k.strip(), v.strip().strip("\"'")
            if v.startswith("[") and v.endswith("]"):
                inner = v[1:-1].strip()
                data[k] = [p.strip().strip("\"'") for p in inner.split(",") if p.strip()]
            else:
                data[k] = v
        return data


def parse_project_ref(s: str) -> tuple[str, int]:
    s = s.strip()
    m = re.match(r"https?://github\.com/(users|orgs)/([^/]+)/projects/(\d+)", s)
    if m:
        return m.group(2), int(m.group(3))
    m = re.match(r"([^/]+)/(\d+)$", s)
    if m:
        return m.group(1), int(m.group(2))
    raise SystemExit(f"bad --project {s!r}; want owner/N or a projects URL")


def discover_repo() -> str:
    env = os.environ.get("GITHUB_REPOSITORY")
    if env and "/" in env:
        return env
    p = run(["gh", "repo", "view", "--json", "nameWithOwner"], check=False)
    if p.returncode == 0 and p.stdout.strip():
        return json.loads(p.stdout)["nameWithOwner"]
    raise SystemExit("not a GitHub repo (gh repo view failed)")


def discover_project(repo: str, cli: str | None) -> tuple[str, int]:
    if cli:
        return parse_project_ref(cli)
    env = os.environ.get("GITHUB_PROJECT")
    if env:
        return parse_project_ref(env)
    here = Path.cwd()
    for root in [here, *here.parents]:
        cfg = load_yaml_map(root / ".grok" / "github-project.yml")
        if cfg.get("project"):
            owner = cfg.get("owner") or repo.split("/")[0]
            return owner, int(str(cfg["project"]).split("/")[-1])
        if (root / ".git").exists():
            break
    raise SystemExit(
        "no project: pass --project owner/N, set GITHUB_PROJECT, or write .grok/github-project.yml"
    )


def ensure_project_scope() -> None:
    p = run(["gh", "auth", "status"], check=False)
    blob = (p.stdout or "") + (p.stderr or "")
    if "project" in blob and "read:project" in blob:
        return
    # gh prints scopes as 'project' after refresh; older lines list Token scopes
    if re.search(r"Token scopes:.*['\"]project['\"]", blob) or "'project'" in blob:
        return
    print(
        "gh token needs project scopes. Run:\n"
        "  gh auth refresh -h github.com -s read:project,project\n"
        "then re-run this skill.",
        file=sys.stderr,
    )
    raise SystemExit(2)


def pri_from_labels(labs: set[str]) -> str | None:
    for p in ("P0", "P1", "P2", "P3"):
        if p in labs:
            return p
    return None


def size_from_body(body: str) -> str | None:
    m = re.search(r"\*\*Effort:\*\*\s*(XS|S|M|L|XL)\b", body or "")
    if m:
        return m.group(1)
    m = re.search(r"(?i)\bsize:\s*(XS|S|M|L|XL)\b", body or "")
    return m.group(1).upper() if m else None


def rank(p: str) -> int:
    return {"P0": 0, "P1": 1, "P2": 2, "P3": 3}.get(p, 9)


def pick_option(wanted: str, options: list[dict], aliases: dict[str, tuple[str, ...]]) -> dict | None:
    names = {o["name"]: o for o in options}
    for alias in aliases.get(wanted, (wanted,)):
        if alias in names:
            return names[alias]
    lower = {o["name"].lower(): o for o in options}
    for alias in aliases.get(wanted, (wanted,)):
        if alias.lower() in lower:
            return lower[alias.lower()]
    return None


def field_by_name(fields: list[dict], *names: str) -> dict | None:
    want = {n.lower() for n in names}
    for f in fields:
        if f.get("name", "").lower() in want:
            return f
    return None


def graphql(query: str, variables: dict):
    return gh_json(
        ["gh", "api", "graphql", "--input", "-"],
        {"query": query, "variables": variables},
    )


def ensure_p3(priority_field: dict) -> dict:
    opts = list(priority_field.get("options") or [])
    if any(o["name"] == "P3" for o in opts):
        return priority_field
    if not any(o["name"] == "P2" for o in opts):
        return priority_field
    payload = []
    colors = {"P0": "RED", "P1": "ORANGE", "P2": "YELLOW", "P3": "GRAY"}
    for o in opts:
        payload.append(
            {
                "id": o["id"],
                "name": o["name"],
                "color": colors.get(o["name"], "GRAY"),
                "description": o.get("description") or o["name"],
            }
        )
    payload.append(
        {
            "name": "P3",
            "color": "GRAY",
            "description": "Later / parked",
        }
    )
    q = """
    mutation($fieldId:ID!, $opts:[ProjectV2SingleSelectFieldOptionInput!]!) {
      updateProjectV2Field(input: {fieldId: $fieldId, singleSelectOptions: $opts}) {
        projectV2Field {
          ... on ProjectV2SingleSelectField { id name options { id name } }
        }
      }
    }
    """
    out = graphql(q, {"fieldId": priority_field["id"], "opts": payload})
    field = (out.get("data") or {}).get("updateProjectV2Field", {}).get("projectV2Field")
    return field or priority_field


def sub_issue_numbers(repo: str, n: int) -> list[int]:
    owner, name = repo.split("/", 1)
    p = run(
        ["gh", "api", f"repos/{owner}/{name}/issues/{n}/sub_issues", "--paginate"],
        check=False,
    )
    if p.returncode == 0 and p.stdout.strip():
        try:
            data = json.loads(p.stdout)
            if isinstance(data, list):
                return [int(x["number"]) for x in data if "number" in x]
        except json.JSONDecodeError:
            pass
    return []


def children_from_body(body: str) -> list[int]:
    nums = []
    for m in re.finditer(r"#(\d+)\b", body or ""):
        nums.append(int(m.group(1)))
    # unique, keep order
    seen = set()
    out = []
    for n in nums:
        if n not in seen:
            seen.add(n)
            out.append(n)
    return out


def open_review_issues(repo: str) -> set[int]:
    """Issue numbers an open PR is recorded as closing.

    GitHub fills closingIssuesReferences when the PR targets the default
    branch. New pull requests target main, so the link is present. A PR
    that only ever targeted integration/v0.1 stays empty until retargeted.
    """
    prs = gh_json(
        [
            "gh",
            "pr",
            "list",
            "--repo",
            repo,
            "--state",
            "open",
            "--limit",
            "100",
            "--json",
            "closingIssuesReferences",
        ]
    )
    out: set[int] = set()
    for pr in prs:
        for ref in pr.get("closingIssuesReferences") or []:
            num = ref.get("number")
            if isinstance(num, int):
                out.add(num)
    return out


def story_status(issue: dict) -> str:
    labs = issue["labs"]
    n = issue["number"]
    title = (issue.get("title") or "").lower()
    if issue["state"] == "CLOSED":
        return "Done"
    # An open PR that GitHub records as closing this issue is In review.
    # Assignee alone must not demote that back to In progress on the next sync.
    if n in issue.get("in_review", set()):
        return "In review"
    if n in issue.get("in_flight", set()) or issue.get("assignees"):
        return "In progress"
    if "continuous" in title or labs & {"a8", "continuous"}:
        return "In progress"
    if labs & PROCESS_LABELS or n in issue.get("gate_issues", set()):
        return "Ready"
    pri = issue.get("pri")
    if pri == "P3" or "(later)" in title:
        return "Backlog"
    if pri in ("P0", "P1", "P2"):
        return "Ready"
    return "Backlog"


def epic_fields(issue: dict, by_num: dict) -> tuple[str | None, str]:
    kids = [by_num[c] for c in issue.get("children", []) if c in by_num]
    open_iss = [k for k in kids if k["state"] == "OPEN"]
    closed = [k for k in kids if k["state"] == "CLOSED"]
    if any(k.get("assignees") or k["number"] in issue.get("in_flight", set()) for k in open_iss):
        best = min(((k.get("pri") or "P3") for k in open_iss), key=rank) if open_iss else "P2"
        return best, "In progress"
    if open_iss:
        best = min(((k.get("pri") or "P3") for k in open_iss), key=rank)
        return best, "Backlog" if best == "P3" else "Ready"
    if closed:
        best = min(((k.get("pri") or "P2") for k in closed), key=rank)
        return best, "Done"
    return issue.get("pri"), "Backlog"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo", help="owner/name (default: current gh repo)")
    ap.add_argument("--project", help="owner/N or GitHub project URL")
    ap.add_argument("--all", action="store_true", help="include every issue, not just labeled")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--issue", type=int, help="update only this issue number")
    ap.add_argument(
        "--status",
        help="force Status: Done, In progress, In review, Ready, Backlog, Halted",
    )
    ap.add_argument(
        "--in-flight",
        default="",
        help="comma issue numbers currently being worked (In progress)",
    )
    args = ap.parse_args()
    if args.status:
        allowed = set(STATUS_ALIASES)
        if args.status not in allowed:
            raise SystemExit(f"--status must be one of {sorted(allowed)}")

    ensure_project_scope()
    repo = args.repo or discover_repo()
    proj_owner, proj_num = discover_project(repo, args.project)
    in_flight = {int(x) for x in args.in_flight.split(",") if x.strip().isdigit()}
    in_review = open_review_issues(repo)

    view = gh_json(
        ["gh", "project", "view", str(proj_num), "--owner", proj_owner, "--format", "json"]
    )
    project_id = view["id"]
    fields = gh_json(
        ["gh", "project", "field-list", str(proj_num), "--owner", proj_owner, "--format", "json"]
    )["fields"]
    status_f = field_by_name(fields, "Status")
    priority_f = field_by_name(fields, "Priority")
    size_f = field_by_name(fields, "Size", "Effort")
    if not status_f:
        raise SystemExit("project has no Status single-select field")
    if priority_f:
        priority_f = ensure_p3(priority_f)
        # refresh options after mutation
        fields = gh_json(
            [
                "gh",
                "project",
                "field-list",
                str(proj_num),
                "--owner",
                proj_owner,
                "--format",
                "json",
            ]
        )["fields"]
        priority_f = field_by_name(fields, "Priority")

    issues = gh_json(
        [
            "gh",
            "issue",
            "list",
            "--repo",
            repo,
            "--state",
            "all",
            "--limit",
            "500",
            "--json",
            "number,title,state,labels,body,url,assignees",
        ]
    )
    by_num = {}
    for i in issues:
        labs = {l["name"] for l in i.get("labels") or []}
        i["labs"] = labs
        i["pri"] = pri_from_labels(labs)
        i["size"] = size_from_body(i.get("body") or "")
        i["assignees"] = i.get("assignees") or []
        i["in_flight"] = in_flight
        i["in_review"] = in_review
        by_num[i["number"]] = i

    cfg = {}
    here = Path.cwd()
    for root in [here, *here.parents]:
        cfg = load_yaml_map(root / ".grok" / "github-project.yml")
        if cfg:
            break
        if (root / ".git").exists():
            break
    include_labels = set(cfg.get("include_labels") or DEFAULT_INCLUDE_LABELS)
    extra_issues = set()
    for x in cfg.get("include_issues") or []:
        extra_issues.add(int(x))
    gate_issues = {int(x) for x in (cfg.get("gate_issues") or [])}

    wanted = []
    for i in issues:
        if args.all or i["number"] in extra_issues or (i["labs"] & include_labels):
            wanted.append(i)
    if args.issue:
        if args.issue not in by_num:
            one = gh_json(
                [
                    "gh",
                    "issue",
                    "view",
                    str(args.issue),
                    "--repo",
                    repo,
                    "--json",
                    "number,title,state,labels,body,url,assignees",
                ]
            )
            labs = {l["name"] for l in one.get("labels") or []}
            one["labs"] = labs
            one["pri"] = pri_from_labels(labs)
            one["size"] = size_from_body(one.get("body") or "")
            one["assignees"] = one.get("assignees") or []
            one["in_flight"] = in_flight
            one["in_review"] = in_review
            by_num[one["number"]] = one
        wanted = [by_num[args.issue]]
    wanted.sort(key=lambda x: x["number"])

    items = gh_json(
        [
            "gh",
            "project",
            "item-list",
            str(proj_num),
            "--owner",
            proj_owner,
            "--format",
            "json",
            "--limit",
            "400",
        ]
    )["items"]
    item_by_num = {}
    for it in items:
        c = it.get("content") or {}
        n = c.get("number")
        if n:
            item_by_num[n] = it["id"]

    print(
        f"repo={repo} project={proj_owner}/{proj_num} wanted={len(wanted)} on_board={len(item_by_num)}",
        flush=True,
    )
    added = 0
    for i in wanted:
        if i["number"] in item_by_num:
            continue
        url = i.get("url") or f"https://github.com/{repo}/issues/{i['number']}"
        if args.dry_run:
            print(f"dry-run add #{i['number']}", flush=True)
            continue
        out = gh_json(
            [
                "gh",
                "project",
                "item-add",
                str(proj_num),
                "--owner",
                proj_owner,
                "--url",
                url,
                "--format",
                "json",
            ]
        )
        item_by_num[i["number"]] = out["id"]
        added += 1
        print(f"added #{i['number']}", flush=True)
    print(f"added {added}", flush=True)

    # epic children
    for i in wanted:
        if "epic" not in i["labs"]:
            continue
        kids = sub_issue_numbers(repo, i["number"])
        if not kids:
            kids = children_from_body(i.get("body") or "")
        i["children"] = kids
        i["in_flight"] = in_flight
        i["in_review"] = in_review
        i["gate_issues"] = gate_issues

    def set_select(item_id: str, field: dict, wanted_name: str, aliases: dict) -> str | None:
        opt = pick_option(wanted_name, field.get("options") or [], aliases)
        if not opt:
            return None
        if args.dry_run:
            return opt["name"]
        run(
            [
                "gh",
                "project",
                "item-edit",
                "--id",
                item_id,
                "--project-id",
                project_id,
                "--field-id",
                field["id"],
                "--single-select-option-id",
                opt["id"],
            ]
        )
        return opt["name"]

    counts = {"Done": 0, "In progress": 0, "Ready": 0, "Backlog": 0, "other": 0}
    updated = 0
    for i in wanted:
        n = i["number"]
        item_id = item_by_num.get(n)
        if not item_id:
            if args.dry_run:
                continue
            print(f"skip #{n} (not on board)", flush=True)
            continue
        i["in_flight"] = in_flight
        i["in_review"] = in_review
        i["gate_issues"] = gate_issues
        pri, size = i.get("pri"), i.get("size")
        if args.status:
            st = args.status
            if "epic" in i["labs"]:
                pri, _ = epic_fields(i, by_num)
        elif "epic" in i["labs"]:
            pri, st = epic_fields(i, by_num)
        else:
            st = story_status(i)
        applied_st = set_select(item_id, status_f, st, STATUS_ALIASES)
        if priority_f and pri:
            set_select(item_id, priority_f, pri, PRIORITY_ALIASES)
        if size_f and size and "epic" not in i["labs"]:
            set_select(item_id, size_f, size, SIZE_ALIASES)
        counts[applied_st or "other"] = counts.get(applied_st or "other", 0) + 1
        updated += 1
        print(f"#{n} {st} {pri or '-'} {size or '-'}", flush=True)

    print(
        f"DONE updated={updated} status={ {k:v for k,v in counts.items() if v} }",
        flush=True,
    )
    print(f"board https://github.com/users/{proj_owner}/projects/{proj_num}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except RuntimeError as e:
        print(e, file=sys.stderr)
        sys.exit(1)
