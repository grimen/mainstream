#!/usr/bin/env python3
"""Link technical terms on the mainstream website to their reference pages.

Run from anywhere:  python3 site/link_refs.py
(build_parity.py runs it too, after regenerating the parity section.)

- Links every mention of each term in refs.REFS.
- Skips headings, buttons, form controls, code commands, the ASCII title
  screen, visually hidden text, the footer and anything already inside a link.
- Safe to rerun: it removes its own earlier links (class="ref") and relinks
  from the current refs.REFS, so a rerun gives the same page.
- Also rewrites the "## Optional" reference list at the end of site/llms.txt.
Standard library only.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from refs import REFS  # noqa: E402

SITE = Path(__file__).resolve().parent
PAGE = SITE / "index.html"
LLMS = SITE / "llms.txt"

SKIP_TAGS = {"svg", "a", "script", "style", "pre", "h1", "h2", "h3", "summary", "button", "title", "kbd",
             "select", "option", "label", "caption", "thead", "time", "footer", "head", "nav"}
SKIP_CLASSES = {
    "sr-only",
    "hiscore",
    "c",
    "bar",
    "stage",
    "badges",
    "clone",
    "tag",
    "st",
    "grp",
    "chips",
    "pm-tools",
    "n",
    "mod",
    "ev",
    "cov",
    "egpu-tag",
}
SCOPES = {"section", "tbody"}
VOID = {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr"}

TERMS = sorted(REFS, key=lambda t: -len(t[0]))
URL = dict(REFS)
PATTERN = re.compile(r"(?<![\w\-/.])(" + "|".join(re.escape(t) for t, _ in TERMS) + r")(?![\w\-])")
# Linking a long term also uses up the shorter terms inside it ("NVIDIA DeepStream" -> "DeepStream", "NVIDIA").
COVERS = {t: {u for u, _ in REFS if u != t and re.search(rf"(?<!\w){re.escape(u)}(?!\w)", t)} for t, _ in REFS}


def link_html(doc: str) -> str:
    # Drop this script's earlier links first, so edits to refs.py always apply on a rerun.
    doc = re.sub(r'<a class="ref" data-ref="[^"]*" href="[^"]*">(.*?)</a>', r"\1", doc)
    parts = re.split(r"(<!--.*?-->|<[^>]+>)", doc, flags=re.S)
    stack: list[tuple[str, bool]] = []  # (tag, skip-here)
    scopes: list[set[str]] = [set()]
    out = []
    for part in parts:
        if part.startswith("<!--") or not part:
            out.append(part)
            continue
        if part.startswith("</"):
            name = part[2:-1].strip().lower()
            while stack:
                tag, _ = stack.pop()
                if tag in SCOPES and len(scopes) > 1:
                    scopes.pop()
                if tag == name:
                    break
            out.append(part)
            continue
        if part.startswith("<"):
            m = re.match(r"<([a-zA-Z0-9]+)", part)
            if not m:
                out.append(part)
                continue
            name = m.group(1).lower()
            cls = re.search(r'\bclass="([^"]*)"', part)
            classes = set(cls.group(1).split()) if cls else set()
            ref = re.search(r'\bdata-ref="([^"]*)"', part)
            if ref:  # an earlier run's link: count it as used
                scopes[-1].add(ref.group(1))
                scopes[-1].update(COVERS.get(ref.group(1), ()))
            if name not in VOID and not part.endswith("/>"):
                stack.append((name, name in SKIP_TAGS or bool(classes & SKIP_CLASSES)))
                if name in SCOPES:
                    scopes.append(set())
            out.append(part)
            continue
        # text node
        if any(skip for _, skip in stack) or not any(t == "body" for t, _ in stack):
            out.append(part)
            continue

        def sub(m: re.Match) -> str:
            term = m.group(1)
            return f'<a class="ref" data-ref="{term}" href="{URL[term]}">{term}</a>'

        out.append(PATTERN.sub(sub, part))
    return "".join(out)


def write_llms_refs() -> None:
    text = LLMS.read_text(encoding="utf-8")
    head = text.split("\n## Optional\n")[0].split("\n## References\n")[0].rstrip("\n")
    seen, lines = set(), []
    for term, url in REFS:
        if term not in seen:
            seen.add(term)
            lines.append(f"- [{term}]({url})")
    LLMS.write_text(head + "\n\n## Optional\n\nBackground references for terms used above; skip them when context is short.\n\n" + "\n".join(lines) + "\n", encoding="utf-8")


def main() -> None:
    before = PAGE.read_text(encoding="utf-8")
    after = link_html(before)
    PAGE.write_text(after, encoding="utf-8")
    write_llms_refs()
    n = after.count('class="ref"')
    print(f"links: {n} on the page, {len(REFS)} terms in llms.txt")


if __name__ == "__main__":
    main()
