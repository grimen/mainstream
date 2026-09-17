#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""gen-elements.py — v1 element inventory generator (compat-surface truth).

Extracts gst_element_register calls + GStreamer property definitions from the
fork sources and renders docs/ELEMENTS.md. Feeds RELEASE-POLICY's generated
compat-claim string. Usage: gen-elements.py <fork-src-root> [> ELEMENTS.md]
"""

import datetime
import pathlib
import re
import sys

PROP = re.compile(
    r'g_object_class_install_property\s*\(\s*gobject_class,\s*"(?P<name>[a-z0-9-]+)"', re.I
)
PROP_NEW = re.compile(r"g_object_class_install_properties\s*\(", re.I)
REG = re.compile(
    r'gst_element_register\s*\(\s*[A-Za-z_]+\s*,\s*"(?P<name>[a-z0-9]+)"\s*,\s*(?P<rank>[^,]+)',
    re.I,
)
PSPEC = re.compile(r'g_param_spec_(?P<type>[a-z]+)\s*\(\s*"(?P<name>[a-z0-9-]+)"', re.I)


def main():
    root = pathlib.Path(sys.argv[1])
    rows = {}
    for f in sorted(root.rglob("*.c*")):
        if any(p in f.parts for p in (".git",)):
            continue
        try:
            text = f.read_text(errors="replace")
        except Exception:
            continue
        regs = REG.findall(text)
        if not regs and "gst_element_register" not in text:
            continue
        props = sorted(set(PSPEC.findall(text)))
        for name, rank in regs:
            rows.setdefault(
                name, {"file": str(f.relative_to(root)), "rank": rank.strip(), "props": props}
            )
        if regs:  # attribute collected props to first element of file (heuristic; manual review)
            pass
    print(f"# ELEMENTS.md — generated {datetime.date.today()} by tools/gen-elements.py")
    print(
        f"# {len(rows)} elements registered in fork sources. v1 support set marked per BOUNDARY.md.\n"
    )
    print("| Element | Registered in | Rank | Properties found (heuristic) | v1 status |")
    print("|---|---|---|---|---|")
    for name in sorted(rows):
        r = rows[name]
        status = "see BOUNDARY.md"  # manual column; enrich after generation
        props = ", ".join(n for _, n in r["props"][:12]) or "—"
        print(
            f"| `{name}` | {r['file']} | {r['rank'][:20]} | {props}{' …' if len(r['props']) > 12 else ''} | {status} |"
        )
    sys.stderr.write(
        f"{len(rows)} elements; heuristic property attribution — review before publishing\n"
    )


if __name__ == "__main__":
    main()
