#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""DeepStream feature-parity report from a CTest run.

The features are DeepStream's own: every page of the official DeepStream 9.1
documentation (tests/parity/ds-docs-9.1.tsv) and every app in the pinned
upstream app trees (UPSTREAM_APPS below). tests/parity/features.tsv maps each
of them to the CTest names that prove it. It holds no status. This script
joins the map with a CTest JUnit result file and prints, per feature:

  pass        every matching test ran and passed
  fail        at least one matching test failed
  not proven  no failure, but a matching test skipped or did not run
  no test     the feature has no test pattern yet

Usage:
  report.py --build build --check
      Validate the map: every doc page and upstream app has a row, and every
      non-empty pattern matches at least one registered test. Exit 1 otherwise.
  report.py --build build --junit build/parity-junit.xml [--out parity.md] [--json parity.json]
      Write the report for that run. The JSON feeds site/build_parity.py.
"""

from __future__ import annotations

import argparse
import datetime as dt
import json
import platform
import re
import subprocess
import sys
import xml.etree.ElementTree as ET
from collections.abc import Iterable
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FEATURES = ROOT / "tests/parity/features.tsv"
DOCS = ROOT / "tests/parity/ds-docs-9.1.tsv"
DOCS_URL = "https://archive.docs.nvidia.com/metropolis/deepstream/9.1/text/"
STATES = ("pass", "fail", "not proven", "no test")
SCOPES = ("in", "out", "info")

# Upstream DeepStream app trees: (group, tree, globs of app directories, names to skip).
# A row may also name a tree itself (app:<tree>) for tests that cover the whole
# tree rather than one app, such as a framework's bindings.
UPSTREAM_APPS = [
    ("SDK sample apps", "src/apps/sample_apps", ["*"], set()),
    ("Service Maker apps", "src/service-maker/sources/apps", ["cpp/*", "python/*/*"], set()),
    (
        "Reference apps",
        "examples/nvidia/deepstream_reference_apps",
        ["*", "legacy_apps/*"],
        {"legacy_apps"},
    ),
    ("Python apps", "examples/nvidia/deepstream_python_apps/apps", ["*"], {"common"}),
    (
        "TAO apps",
        "src/apps/tao_apps",
        [
            "apps/tao_classifier",
            "apps/tao_detection",
            "apps/tao_segmentation",
            "apps/tao_others/*",
            "pysm-apps/tao_detection",
            "pysm-apps/tao_segmentation",
            "pysm-apps/tao_others/*",
        ],
        {"common"},
    ),
    ("YOLO DeepStream", "examples/nvidia/yolo_deepstream", ["deepstream_yolo"], set()),
    ("Savant samples", "examples/savant", ["samples/*"], {"assets"}),
]


@dataclass
class Feature:
    source: str
    name: str
    pattern: str
    scope: str
    line: int

    def regex(self) -> re.Pattern[str] | None:
        return re.compile(self.pattern) if self.pattern else None

    @property
    def page(self) -> str | None:
        if not self.source.startswith("docs:"):
            return None
        return self.source[len("docs:") :].split("#", 1)[0]

    @property
    def app(self) -> str | None:
        return self.source[len("app:") :] if self.source.startswith("app:") else None


def read_tsv(path: Path, header: list[str]) -> list[tuple[int, list[str]]]:
    rows: list[tuple[int, list[str]]] = []
    header_seen = False
    for number, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not raw.strip() or raw.startswith("#"):
            continue
        cols = [c.strip() for c in raw.split("\t")]
        if not header_seen:
            if cols != header:
                raise SystemExit(f"{path}:{number}: bad header {cols}, want {header}")
            header_seen = True
            continue
        if len(cols) != len(header):
            raise SystemExit(
                f"{path}:{number}: want {len(header)} tab-separated columns, got {len(cols)}"
            )
        rows.append((number, cols))
    if not header_seen:
        raise SystemExit(f"{path}: no header row")
    return rows


def load_features(path: Path = FEATURES) -> list[Feature]:
    rows = []
    for number, (source, name, pattern, scope) in read_tsv(
        path, ["source", "feature", "tests", "scope"]
    ):
        if not (source.startswith("docs:") or source.startswith("app:")):
            raise SystemExit(
                f"{path}:{number}: source must start with docs: or app:, got {source!r}"
            )
        if scope not in SCOPES:
            raise SystemExit(f"{path}:{number}: scope must be one of {SCOPES}, got {scope!r}")
        if scope != "in" and pattern:
            raise SystemExit(f"{path}:{number}: an {scope} row has no tests")
        rows.append(Feature(source, name, pattern, scope, number))
    return rows


def load_docs(path: Path = DOCS) -> dict[str, str]:
    """Official doc page -> title."""
    return {page: title for _, (page, title) in read_tsv(path, ["page", "title"])}


def upstream_apps(root: Path = ROOT) -> tuple[dict[str, str], list[str]]:
    """App directory (repo-relative) -> group, plus errors for trees that are missing."""
    apps: dict[str, str] = {}
    errors = []
    for group, tree, globs, skip in UPSTREAM_APPS:
        base = root / tree
        if not base.is_dir() or not any(base.iterdir()):
            errors.append(f"{group}: {tree} is missing; run `git submodule update --init {tree}`")
            continue
        for pattern in globs:
            for path in sorted(base.glob(pattern)):
                if path.is_dir() and path.name not in skip:
                    apps[path.relative_to(root).as_posix()] = group
    return apps, errors


def registered_tests(build: Path, ctest: str = "ctest") -> list[str]:
    out = subprocess.run(
        [ctest, "--test-dir", str(build), "--show-only=json-v1"],
        check=True,
        capture_output=True,
        text=True,
    ).stdout
    return [t["name"] for t in json.loads(out).get("tests", [])]


OPT_IN_LIST = "opt_in_tests.txt"


def opt_in_tests(build: Path) -> list[str]:
    """Tests the build leaves unregistered because their opt-in option is OFF.

    CMake's mainstream_opt_in_tests() writes "<option>\t<test>" lines; the
    names are real tests, registered when the option is ON (AMD acceptance).
    """
    path = build / OPT_IN_LIST
    if not path.is_file():
        return []
    names = []
    for line in path.read_text(encoding="utf-8").splitlines():
        if "\t" in line:
            names.append(line.split("\t", 1)[1].strip())
    return names


def check(features: list[Feature], tests: list[str], opt_in: Iterable[str] = ()) -> list[str]:
    errors = []
    known = list(tests) + list(opt_in)
    seen = set()
    for f in features:
        key = (f.source, f.name)
        if key in seen:
            errors.append(f"line {f.line}: duplicate feature {f.name!r} for {f.source}")
        seen.add(key)
        if not f.pattern:
            continue
        try:
            rx = f.regex()
        except re.error as exc:
            errors.append(f"line {f.line}: {f.name}: bad pattern {f.pattern!r}: {exc}")
            continue
        if not any(rx.fullmatch(t) for t in known):
            errors.append(
                f"line {f.line}: {f.name}: pattern {f.pattern!r} matches no registered test"
            )
    return errors


TREES = {tree: group for group, tree, *_ in UPSTREAM_APPS}


def coverage(features: list[Feature], docs: dict[str, str], apps: dict[str, str]) -> list[str]:
    """Every doc page and upstream app has a row; no row names a page or app that does not exist."""
    errors = []
    pages = {f.page for f in features if f.page}
    mapped_apps = {f.app for f in features if f.app}
    errors += [f"doc page {p} ({docs[p]}) has no row" for p in docs if p not in pages]
    errors += [f"{apps[a]}: {a} has no row" for a in apps if a not in mapped_apps]
    for f in features:
        if f.page and f.page not in docs:
            errors.append(f"line {f.line}: {f.page} is not a DeepStream 9.1 doc page")
        if f.app and f.app not in apps and f.app not in TREES:
            errors.append(f"line {f.line}: {f.app} is not an upstream app directory")
    return errors


def junit_results(path: Path) -> dict[str, str]:
    """CTest JUnit status per test: pass, fail, or skip."""
    results: dict[str, str] = {}
    for case in ET.parse(path).getroot().iter("testcase"):
        name = case.get("name", "")
        status = case.get("status", "")
        if case.find("failure") is not None or case.find("error") is not None or status == "fail":
            results[name] = "fail"
        elif case.find("skipped") is not None or status in ("notrun", "disabled"):
            results[name] = "skip"
        elif status == "run":
            results[name] = "pass"
        else:
            results[name] = "skip"
    return results


def judge(
    feature: Feature, tests: list[str], results: dict[str, str]
) -> tuple[str, list[tuple[str, str]]]:
    if not feature.pattern:
        return "no test", []
    rx = feature.regex()
    matched = [(t, results.get(t, "not run")) for t in tests if rx.fullmatch(t)]
    if not matched:
        return "no test", []
    states = {s for _, s in matched}
    if "fail" in states:
        return "fail", matched
    if states == {"pass"}:
        return "pass", matched
    return "not proven", matched


def run(cmd: list[str]) -> str:
    try:
        return subprocess.run(cmd, capture_output=True, text=True, timeout=30).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return ""


def machine() -> list[tuple[str, str]]:
    sha = run(["git", "-C", str(ROOT), "rev-parse", "HEAD"]) or "unknown"
    dirty = run(["git", "-C", str(ROOT), "status", "--porcelain", "--untracked-files=no"])
    gpus = [
        line.split(": ", 1)[-1]
        for line in run(["lspci"]).splitlines()
        if re.search(r"VGA|3D controller|Display controller", line)
    ]
    rocm = ""
    info = Path("/opt/rocm/.info/version")
    if info.exists():
        rocm = info.read_text().strip()
    cpu = ""
    for line in (
        Path("/proc/cpuinfo").read_text().splitlines() if Path("/proc/cpuinfo").exists() else []
    ):
        if line.startswith("model name"):
            cpu = line.split(":", 1)[1].strip()
            break
    return [
        ("Commit", sha + (" (uncommitted changes)" if dirty else "")),
        ("Date", dt.datetime.now(dt.UTC).strftime("%Y-%m-%d %H:%M UTC")),
        ("CPU", cpu or platform.processor() or "unknown"),
        ("GPU", "; ".join(gpus) or "none found"),
        ("ROCm", rocm or "not installed"),
        ("/dev/kfd", "present" if Path("/dev/kfd").exists() else "absent"),
        ("Kernel", platform.release()),
    ]


def collect(
    features: list[Feature],
    tests: list[str],
    results: dict[str, str],
    docs: dict[str, str],
    apps: dict[str, str],
) -> dict:
    """The report as data: Markdown and JSON are both rendered from this."""
    judged = [(f, *judge(f, tests, results)) for f in features if f.scope == "in"]

    def rows(subset):
        return [
            {
                "feature": f.name,
                "source": f.source,
                "state": state,
                "tests": [{"name": t, "state": s} for t, s in matched],
            }
            for f, state, matched in subset
        ]

    groups = []
    for page, title in docs.items():
        subset = [j for j in judged if j[0].page == page]
        if subset:
            groups.append(
                {"kind": "docs", "title": title, "url": DOCS_URL + page, "rows": rows(subset)}
            )
    for group, *_ in UPSTREAM_APPS:
        subset = [
            j for j in judged if j[0].app and apps.get(j[0].app, TREES.get(j[0].app)) == group
        ]
        if subset:
            groups.append({"kind": "apps", "title": group, "url": "", "rows": rows(subset)})
    mapped = {t for f in features if f.pattern for t in tests if f.regex().fullmatch(t)}
    counts = {}
    for kind in ("docs", "apps"):
        states = [r["state"] for g in groups if g["kind"] == kind for r in g["rows"]]
        counts[kind] = {s: states.count(s) for s in STATES} | {"total": len(states)}
    return {
        "machine": dict(machine()),
        "counts": counts,
        "groups": groups,
        "out": [f.name for f in features if f.scope == "out"],
        "info": [f.name for f in features if f.scope == "info"],
        "outside_map": [t for t in tests if t not in mapped],
    }


def counts_line(c: dict) -> str:
    return (
        f"**{c['pass']} pass · {c['fail']} fail · {c['not proven']} not proven · "
        f"{c['no test']} no test** (of {c['total']})"
    )


def markdown(data: dict) -> str:
    lines = ["# DeepStream 9.1 feature parity", ""]
    lines.append(
        "Generated by `just parity` from a CTest run. Valid only for the commit and machine below."
    )
    lines.append("")
    lines += [f"- **{k}:** {v}" for k, v in data["machine"].items()]
    lines += [
        "",
        f"- Documented features: {counts_line(data['counts']['docs'])}",
        f"- DeepStream apps: {counts_line(data['counts']['apps'])}",
        "",
        "A feature passes only when every test mapped to it ran and passed here. "
        "A skipped test does not prove parity.",
    ]
    for kind, heading, intro in (
        (
            "docs",
            "Documented features",
            f"One section per page of the [DeepStream 9.1 documentation]({DOCS_URL}DS_Overview.html).",
        ),
        (
            "apps",
            "DeepStream apps",
            "Every app directory in the pinned upstream app trees, including the Savant samples.",
        ),
    ):
        lines += ["", f"## {heading}", "", intro]
        for g in (g for g in data["groups"] if g["kind"] == kind):
            title = f"[{g['title']}]({g['url']})" if g["url"] else g["title"]
            lines += ["", f"### {title}", "", "| Feature | Result | Tests |", "|---|---|---|"]
            for r in g["rows"]:
                detail = ", ".join(f"`{t['name']}` {t['state']}" for t in r["tests"]) or "—"
                lines.append(f"| {r['feature']} | {r['state']} | {detail} |")
    if data["out"]:
        lines += ["", "## Out of scope", ""] + [f"- {n}" for n in data["out"]]
    if data["outside_map"]:
        lines += [
            "",
            "## Tests outside the feature map",
            "",
            "These tests ran but prove no DeepStream 9.1 documented feature or app "
            "(build checks, mainstream tools, elements the 9.1 docs do not cover).",
            "",
            ", ".join(f"`{t}`" for t in data["outside_map"]),
        ]
    if data["info"]:
        lines += ["", "## Doc pages that describe no runtime feature", "", ", ".join(data["info"])]
    return "\n".join(lines) + "\n"


def report(
    features: list[Feature],
    tests: list[str],
    results: dict[str, str],
    docs: dict[str, str],
    apps: dict[str, str],
) -> str:
    return markdown(collect(features, tests, results, docs, apps))


def main() -> int:
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("--build", type=Path, default=ROOT / "build", help="CTest build directory")
    ap.add_argument("--features", type=Path, default=FEATURES)
    ap.add_argument("--docs", type=Path, default=DOCS)
    ap.add_argument("--ctest", default="ctest", help="ctest executable")
    ap.add_argument("--check", action="store_true", help="validate the feature map only")
    ap.add_argument("--junit", type=Path, help="CTest --output-junit file from the run")
    ap.add_argument("--out", type=Path, help="write the Markdown report here instead of stdout")
    ap.add_argument(
        "--json", type=Path, help="also write the report as JSON (input for site/build_parity.py)"
    )
    args = ap.parse_args()

    features = load_features(args.features)
    docs = load_docs(args.docs)
    apps, tree_errors = upstream_apps()
    tests = registered_tests(args.build, args.ctest)
    if args.check:
        opt_in = opt_in_tests(args.build)
        errors = tree_errors + coverage(features, docs, apps) + check(features, tests, opt_in)
        for e in errors:
            print(f"parity map: {e}", file=sys.stderr)
        if errors:
            return 1
        print(
            f"parity map: {len(docs)} doc pages, {len(apps)} upstream apps, {len(features)} rows, "
            f"{len(tests)} registered tests, {len(opt_in)} opt-in tests, all covered"
        )
        return 0
    if not args.junit:
        ap.error("--junit is required unless --check is given")
    for e in tree_errors:
        print(f"parity report: warning: {e}", file=sys.stderr)
    data = collect(features, tests, junit_results(args.junit), docs, apps)
    if args.json:
        args.json.write_text(json.dumps(data, indent=1) + "\n", encoding="utf-8")
        print(f"wrote {args.json}")
    text = markdown(data)
    if args.out:
        args.out.write_text(text, encoding="utf-8")
        print(f"wrote {args.out}")
    else:
        sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
