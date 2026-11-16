#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from html.parser import HTMLParser
from pathlib import Path

SITE = Path(__file__).resolve().parent
VOID = {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "param", "source", "track", "wbr"}


class Validate(HTMLParser):
    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.stack = []
        self.ids = set()

    def handle_starttag(self, tag, attrs):
        for key, value in attrs:
            if key == "id":
                assert value not in self.ids, f"duplicate id: {value}"
                self.ids.add(value)
            if key in ("src", "href") and value and not value.startswith(
                ("http://", "https://", "#", "mailto:", "data:")
            ):
                target = SITE / value.split("#", 1)[0].split("?", 1)[0]
                assert target.exists(), f"missing local asset: {value}"
        if tag not in VOID:
            self.stack.append(tag)

    def handle_startendtag(self, tag, attrs):
        self.handle_starttag(tag, attrs)
        if tag not in VOID:
            self.handle_endtag(tag)

    def handle_endtag(self, tag):
        assert self.stack, f"unexpected closing tag: {tag}"
        assert self.stack[-1] == tag, f"closing {tag} while {self.stack[-1]} is open"
        self.stack.pop()


def main():
    validator = Validate()
    validator.feed((SITE / "index.html").read_text())
    validator.close()
    assert not validator.stack, f"unclosed tags: {validator.stack}"
    print(f"PASS: site structure, {len(validator.ids)} unique IDs, and local assets")


if __name__ == "__main__":
    main()
