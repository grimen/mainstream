#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Print the DeepStream docs page list (tests/parity/ds-docs-<ver>.tsv) from one cached page.

Every page of the DeepStream docs carries the full table of contents in its
sidebar. Give it any page from the dump-deepstream-docs.sh cache:

    python3 -I docs_toc.py ~/.cache/mainstream/deepstream-docs/9.1/nvidia-text/DS_plugin_Intro.html 9.1 \
        > tests/parity/ds-docs-9.1.tsv

Only page names and titles are written; no NVIDIA text is copied.
"""

import html
import re
import sys


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    page, version = sys.argv[1], sys.argv[2]
    text = open(page, encoding="utf-8", errors="ignore").read()
    pages: dict[str, str] = {}
    for href, label in re.findall(
        r'<a class="reference internal" href="([^"#]+)(?:#[^"]*)?">(.*?)</a>', text, re.S
    ):
        pages.setdefault(href, html.unescape(re.sub("<[^>]+>", "", label)).strip())
    if not pages:
        print(f"no table of contents found in {page}", file=sys.stderr)
        return 1
    print(f"# DeepStream {version} documentation pages, in table-of-contents order.")
    print(
        f"# Source: the sidebar of https://archive.docs.nvidia.com/metropolis/deepstream/{version}/text/DS_Overview.html"
    )
    print("# Page names and titles only. Refresh with the deepstream-parity skill when NVIDIA")
    print("# publishes a new version. tests/parity/features.tsv needs a row for every page.")
    print("page\ttitle")
    for href, title in pages.items():
        print(f"{href}\t{title}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
