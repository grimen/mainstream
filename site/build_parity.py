#!/usr/bin/env python3
"""Render a parity report into the parity section of site/index.html.

    just parity                                            # writes build/parity.json
    python3 site/build_parity.py --report build/parity.json

It replaces everything between <!-- parity:start --> and <!-- parity:end -->
with a static HTML table, so search engines and agents read every row
without JavaScript. The page script adds the filter on top.

Parity is what the test suite proves on the machine that ran it, so the table
is only ever built from a report of a real run (tools/parity/report.py
--json). Without --report the section says how to produce one and shows no
numbers: the committed page never carries a stale result.
Standard library only.
"""

from __future__ import annotations

import argparse
import html
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "site"))
PAGE = ROOT / "site" / "index.html"
REPO = "https://github.com/grimen/mainstream"
DOCS = "https://archive.docs.nvidia.com/metropolis/deepstream/9.1/text/DS_Overview.html"
START, END = "<!-- parity:start -->", "<!-- parity:end -->"

# Report verdict -> (css key, label, glyph)
STATE = {
    "pass": ("done", "pass", "●"),
    "not proven": ("progress", "not proven", "◐"),
    "fail": ("fail", "fail", "✕"),
    "no test": ("planned", "no test", "○"),
}
OUT = ("out", "out of scope", "–")


def esc(text: str) -> str:
    return html.escape(str(text), quote=True)


def head(intro: str) -> str:
    return f"""<section id="parity" aria-labelledby="parity-h">
  <div class="wrap">
    <p class="stage"><i style="--c:var(--lime)" aria-hidden="true">■</i> Stage 04 · Parity</p>
    <h2 id="parity-h">Feature parity, row by row.</h2>
    <p class="lede">{intro}</p>"""


def placeholder() -> str:
    intro = (
        f'Every page of the <a href="{DOCS}">DeepStream 9.1 documentation</a> and every upstream '
        "DeepStream app and Savant sample, mapped to the tests that prove it on AMD "
        f'(<a href="{REPO}/blob/main/tests/parity/features.tsv">tests/parity/features.tsv</a>). '
        "Results come only from a test run: run <code>just parity</code> on the hardware in question "
        "and read <code>build/parity.md</code>. No run has been published here yet."
    )
    return f"{START}\n{head(intro)}\n  </div>\n</section>\n{END}"


def pct(n: int, d: int) -> str:
    v = 100 * n / d if d else 0
    return "&lt;1%" if 0 < v < 1 else f"{round(v)}%"


def summary(label: str, c: dict) -> str:
    return (
        f'<div class="st-done"><dt>{label}</dt><dd><b>{c["pass"]}/{c["total"]}</b> pass · '
        f"{pct(c['pass'], c['total'])}; {c['fail']} fail, {c['not proven']} not proven, "
        f"{c['no test']} no test</dd></div>"
    )


def render(data: dict) -> str:
    m = data["machine"]
    intro = (
        f'Every page of the <a href="{DOCS}">DeepStream 9.1 documentation</a> and every upstream '
        "DeepStream app and Savant sample, judged by the tests mapped to it in "
        f'<a href="{REPO}/blob/main/tests/parity/features.tsv">tests/parity/features.tsv</a>. '
        "A feature passes only when every mapped test ran and passed; a skip proves nothing. "
        f"Run on {esc(m.get('GPU', 'unknown GPU'))} (ROCm {esc(m.get('ROCm', '?'))}) at commit "
        f"<code>{esc(m.get('Commit', '?')[:12])}</code>, {esc(m.get('Date', ''))}."
    )
    counts: dict[str, int] = {}
    bodies = []
    for i, g in enumerate(data["groups"]):
        rows = []
        for r in g["rows"]:
            k, label, glyph = STATE[r["state"]]
            counts[k] = counts.get(k, 0) + 1
            tests = ", ".join(
                f"<code>{esc(t['name'])}</code> {esc(t['state'])}" for t in r["tests"]
            )
            rows.append(
                f'<tr data-status="{k}"><th scope="row" class="f">{esc(r["feature"])}</th>'
                f'<td class="nv">{esc(g["title"])}</td>'
                f'<td class="amd"><span class="st st-{k}"><span aria-hidden="true">{glyph}</span> {label}</span>'
                + (f'<span class="ev">{tests}</span>' if tests else "")
                + "</td></tr>"
            )
        title = f'<a href="{esc(g["url"])}">{esc(g["title"])}</a>' if g["url"] else esc(g["title"])
        bodies.append(
            f'<tbody data-group="g{i}"><tr class="grp"><th colspan="3" scope="rowgroup">'
            f'{title} <span class="n">{len(g["rows"])}</span></th></tr>\n'
            + "\n".join(rows)
            + "\n</tbody>"
        )
    if data["out"]:
        k, label, glyph = OUT
        counts[k] = len(data["out"])
        rows = [
            f'<tr data-status="{k}"><th scope="row" class="f">{esc(n)}</th><td class="nv"></td>'
            f'<td class="amd"><span class="st st-{k}"><span aria-hidden="true">{glyph}</span> {label}</span></td></tr>'
            for n in data["out"]
        ]
        bodies.append(
            f'<tbody data-group="out"><tr class="grp"><th colspan="3" scope="rowgroup">Out of scope '
            f'<span class="n">{len(rows)}</span></th></tr>\n' + "\n".join(rows) + "\n</tbody>"
        )
    chips = "".join(
        f'<button type="button" class="chip st-{k}" aria-pressed="false" data-status="{k}">'
        f'<span aria-hidden="true">{g}</span> {lbl} <span class="n">{counts.get(k, 0)}</span></button>'
        for k, lbl, g in [*STATE.values(), OUT]
    )
    opts = "".join(
        f'<option value="g{i}">{esc(g["title"])}</option>' for i, g in enumerate(data["groups"])
    )
    total = sum(len(g["rows"]) for g in data["groups"])
    return f"""{START}
{head(intro)}

    <dl class="pm-sum">
      {summary("Documented features", data["counts"]["docs"])}
      {summary("DeepStream apps", data["counts"]["apps"])}
    </dl>

    <div class="pm-tools">
      <label class="pm-search"><span class="sr-only">Filter features</span>
        <input type="search" id="pm-q" placeholder="Filter: nvinfer, tracker, deepstream-test3 …" autocomplete="off" spellcheck="false">
        <kbd aria-hidden="true">/</kbd>
      </label>
      <label class="pm-group"><span class="sr-only">Section</span>
        <select id="pm-g"><option value="">All sections</option>{opts}</select>
      </label>
      <div class="chips" role="group" aria-label="Filter by result">{chips}</div>
    </div>
    <p class="pm-count" id="pm-count" aria-live="polite">{total} features and apps</p>

    <div class="pm-scroll">
      <table class="pm" id="pm">
        <caption class="sr-only">DeepStream 9.1 features and apps: test results for mainstream on AMD</caption>
        <thead><tr>
          <th scope="col" class="f">Feature</th>
          <th scope="col" class="nv">DeepStream 9.1 source</th>
          <th scope="col" class="amd">mainstream · AMD</th>
        </tr></thead>
{chr(10).join(bodies)}
      </table>
      <p class="pm-empty" id="pm-empty" hidden>No feature matches. Try fewer letters, or clear the result filter.</p>
    </div>
  </div>
</section>
{END}"""


def main() -> None:
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("--report", type=Path, help="JSON from tools/parity/report.py --json")
    args = ap.parse_args()
    section = (
        render(json.loads(args.report.read_text(encoding="utf-8")))
        if args.report
        else placeholder()
    )
    page = PAGE.read_text(encoding="utf-8")
    i, j = page.index(START), page.index(END) + len(END)
    PAGE.write_text(page[:i] + section + page[j:], encoding="utf-8")
    print(
        f"wrote parity section from {args.report}"
        if args.report
        else "wrote parity placeholder (no report)"
    )
    import link_refs  # link terms in the page

    link_refs.main()


if __name__ == "__main__":
    main()
