#!/usr/bin/env python3
"""Render docs/PARITY.md into the parity section of site/index.html.

Run from anywhere:  python3 site/build_parity.py
It replaces everything between <!-- parity:start --> and <!-- parity:end -->
with a static HTML table, so search engines and agents read every row
without JavaScript. The page script adds the filter on top.
Standard library only.
"""
from __future__ import annotations

import html
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "site"))
import nvidia_docs  # noqa: E402
PARITY = ROOT / "docs" / "PARITY.md"
PAGE = ROOT / "site" / "index.html"
REPO = "https://github.com/grimen/mainstream"
START, END = "<!-- parity:start -->", "<!-- parity:end -->"

# How NVIDIA DeepStream itself implements each section (public DeepStream docs).
NVIDIA_STACK = {
    "1": "CUDA memory",
    "2": "NvDs metadata (host)",
    "3": "TensorRT · Triton",
    "4": "CUDA batching",
    "5": "CUDA · VIC",
    "6": "NVDEC · NVENC",
    "7": "closed NvMOT libraries",
    "8": "NVIDIA protocol adapters",
    "9": "CUDA · TensorRT",
    "apps": "Canonical application",
    "10": "DeepStream REST / IoT",
    "11": "pyds · Service Maker",
    "12": None,  # per row, from the "NVIDIA path" column
    "13": "NVIDIA product",
}

# Lifecycle/completeness -> (css key, short label, glyph)
STATUS = {
    "done · full": ("done", "done", "●"),
    "done · partial": ("partial", "partial", "◑"),
    "progress · partial": ("progress", "in progress", "◐"),
    "progress · full": ("progress", "in progress", "◐"),
    "planned · none": ("planned", "planned", "○"),
    "planned": ("planned", "planned", "○"),
    "out-v1": ("out", "not wrapping", "✕"),
}


def inline(md: str) -> str:
    """Tiny Markdown-to-HTML for table cells: code, links, bold, issue refs."""
    out = []
    for i, part in enumerate(re.split(r"(`[^`]*`)", md)):
        if i % 2:  # code span
            out.append(f"<code>{html.escape(part[1:-1])}</code>")
            continue
        t = html.escape(part, quote=False)
        t = re.sub(r"\*\*(.+?)\*\*", r"\1", t)
        t = re.sub(r"\[([^\]]+)\]\((https?://[^)]+)\)", r'<a href="\2">\1</a>', t)
        t = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", t)  # repo-relative links: keep the text
        out.append(t)
    return "".join(out).strip()


def cells(line: str) -> list[str]:
    return [c.strip() for c in line.strip().strip("|").split("|")]


def parse(md: str):
    groups, cur, header, stamp = [], None, None, ""
    for line in md.splitlines():
        m = re.match(r"^## (\d+)\. (.+)", line)
        if m:
            key, title = m.group(1), m.group(2).strip()
            cur = None
            if 1 <= int(key) <= 13:
                cur = {"key": key, "title": title, "rows": []}
                groups.append(cur)
            header = None
            continue
        if line.startswith("### Apps") and cur:
            cur = {"key": "apps", "title": "Sample apps", "rows": []}
            groups.append(cur)
            header = None
            continue
        if line.startswith("| Last scored |"):
            stamp = cells(line)[1]
        if not cur or not line.startswith("|"):
            continue
        row = cells(line)
        if header is None:
            header = [h.lower() for h in row]
            continue
        if set(line) <= set("|-: "):
            continue
        r = dict(zip(header, row))
        name = r.get("feature") or r.get("app") or r.get("module") or ""
        status = r.get("status", "").strip("`")
        if status not in STATUS:
            continue
        cur["rows"].append({
            "name": name,
            "status": status,
            "effort": r.get("effort", "—"),
            "amd": r.get("amd", ""),
            "evidence": r.get("evidence") or r.get("why not a wrap") or "",
            "nvidia": r.get("nvidia path", ""),
        })
    return [g for g in groups if g["rows"]], stamp


def summary(groups) -> dict:
    """Counts behind the headline numbers. Features = PARITY.md sections 1-13 (its scoreboard);
    sample apps are tracked separately, as in PARITY.md."""
    feat = [r for g in groups if g["key"] != "apps" for r in g["rows"]]
    apps = [r for g in groups if g["key"] == "apps" for r in g["rows"]]
    k = lambda rows, key: sum(1 for r in rows if STATUS[r["status"]][0] == key)  # noqa: E731
    return {
        "features": len(feat), "done": k(feat, "done"), "partial": k(feat, "partial"),
        "progress": k(feat, "progress"), "planned": k(feat, "planned"), "out": k(feat, "out"),
        "apps": len(apps), "apps_done": k(apps, "done"), "apps_partial": k(apps, "partial"),
        "apps_progress": k(apps, "progress"), "apps_planned": k(apps, "planned"),
    }


def pct(n: int, d: int) -> str:
    v = 100 * n / d if d else 0
    return "&lt;1%" if 0 < v < 1 else f"{round(v)}%"


def render(groups, stamp) -> str:
    sm = summary(groups)
    counts = {}
    for g in groups:
        for r in g["rows"]:
            k = STATUS[r["status"]][0]
            counts[k] = counts.get(k, 0) + 1
    total = sum(counts.values())
    chips = "".join(
        f'<button type="button" class="chip st-{k}" aria-pressed="false" data-status="{k}">'
        f'<span aria-hidden="true">{g}</span> {lbl} <span class="n">{counts.get(k, 0)}</span></button>'
        for k, lbl, g in [("done", "done", "●"), ("partial", "partial", "◑"), ("progress", "in progress", "◐"),
                          ("planned", "planned", "○"), ("out", "not wrapping", "✕")]
    )
    opts = "".join(f'<option value="{g["key"]}">{html.escape(g["title"])}</option>' for g in groups)
    bodies = []
    for g in groups:
        rows = []
        for r in g["rows"]:
            k, lbl, glyph = STATUS[r["status"]]
            nv = r["nvidia"] if g["key"] == "12" else NVIDIA_STACK.get(g["key"], "")
            nv_html = inline(nv) if nv else ""
            how = inline(r["amd"]) if r["amd"] and r["amd"] not in ("n/a",) else ""
            ev = inline(r["evidence"])
            eff = r["effort"] if r["effort"] not in ("—", "-", "") else ""
            rows.append(
                f'<tr data-status="{k}">'
                f'<th scope="row" class="f">{nvidia_docs.feature_html(r["name"], g["key"], inline)}</th>'
                f'<td class="nv">{nv_html}</td>'
                f'<td class="amd"><span class="st st-{k}"><span aria-hidden="true">{glyph}</span> {lbl}</span>'
                + (f' <span class="eff" title="Remaining effort">effort {html.escape(eff)}</span>' if eff else "")
                + (f'<span class="how">{how}</span>' if how else "")
                + (f'<span class="ev">{ev}</span>' if ev else "")
                + '</td></tr>'
            )
        bodies.append(
            f'<tbody data-group="{g["key"]}"><tr class="grp"><th colspan="3" scope="rowgroup">'
            f'{html.escape(g["title"])} <span class="n">{len(g["rows"])}</span></th></tr>\n'
            + "\n".join(rows) + "\n</tbody>"
        )
    return f"""{START}
<section id="parity" aria-labelledby="parity-h">
  <div class="wrap">
    <p class="stage"><i style="--c:var(--lime)" aria-hidden="true">■</i> Stage 04 · Parity</p>
    <h2 id="parity-h">Feature parity, row by row.</h2>
    <p class="lede">Every DeepStream 9.1 feature we track, how NVIDIA does it, and how mainstream does it on AMD. Generated from <a href="{REPO}/blob/main/docs/PARITY.md">PARITY.md</a>, last scored <time datetime="{html.escape(stamp)}">{html.escape(stamp)}</time>. Applications count as done only when the pinned canonical source runs without per-test runtime stand-ins and its functional output is verified.</p>

    <dl class="pm-sum">
      <div class="st-done"><dt>Done</dt><dd><b>{sm["done"]}/{sm["features"]}</b> features · {pct(sm["done"], sm["features"])}</dd></div>
      <div class="st-partial"><dt>Done, incl. partial</dt><dd><b>{sm["done"] + sm["partial"]}/{sm["features"]}</b> · {pct(sm["done"] + sm["partial"], sm["features"])}</dd></div>
      <div class="st-progress"><dt>In progress</dt><dd><b>{sm["progress"]}</b> · {pct(sm["progress"], sm["features"])}</dd></div>
      <div class="st-planned"><dt>Planned</dt><dd><b>{sm["planned"]}</b> · {pct(sm["planned"], sm["features"])}</dd></div>
      <div class="st-out"><dt>Not wrapping</dt><dd><b>{sm["out"]}</b> · {pct(sm["out"], sm["features"])}</dd></div>
      <div class="apps"><dt>Sample apps (separate)</dt><dd><b>{sm["apps_done"]}/{sm["apps"]}</b> done · {pct(sm["apps_done"], sm["apps"])}; {sm["apps_partial"]} partial, {sm["apps_progress"]} in progress, {sm["apps_planned"]} deferred</dd></div>
    </dl>

    <div class="pm-tools">
      <label class="pm-search"><span class="sr-only">Filter features</span>
        <input type="search" id="pm-q" placeholder="Filter: nvinfer onnx, tracker, h265 …" autocomplete="off" spellcheck="false">
        <kbd aria-hidden="true">/</kbd>
      </label>
      <label class="pm-group"><span class="sr-only">Section</span>
        <select id="pm-g"><option value="">All sections</option>{opts}</select>
      </label>
      <div class="chips" role="group" aria-label="Filter by mainstream status">{chips}</div>
    </div>
    <p class="pm-count" id="pm-count" aria-live="polite">{sm["features"]} features · {sm["apps"]} sample apps</p>

    <div class="pm-scroll">
      <table class="pm" id="pm">
        <caption class="sr-only">DeepStream 9.1 features: NVIDIA DeepStream versus mainstream on AMD</caption>
        <thead><tr>
          <th scope="col" class="f">Feature</th>
          <th scope="col" class="nv">NVIDIA DeepStream 9.1</th>
          <th scope="col" class="amd">mainstream · AMD</th>
        </tr></thead>
{chr(10).join(bodies)}
      </table>
      <p class="pm-empty" id="pm-empty" hidden>No feature matches. Try fewer letters, or clear the status filter.</p>
    </div>
  </div>
</section>
{END}"""


def main() -> None:
    groups, stamp = parse(PARITY.read_text(encoding="utf-8"))
    page = PAGE.read_text(encoding="utf-8")
    i, j = page.index(START), page.index(END) + len(END)
    PAGE.write_text(page[:i] + render(groups, stamp) + page[j:], encoding="utf-8")
    n = sum(len(g["rows"]) for g in groups)
    print(f"wrote {n} rows in {len(groups)} groups, scored {stamp}")
    import link_refs  # link terms in the fresh table (and the rest of the page)
    link_refs.main()


if __name__ == "__main__":
    main()
