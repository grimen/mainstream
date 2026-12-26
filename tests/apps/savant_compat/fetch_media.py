#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Build the Savant test clips listed in tests/fixtures/savant_compat/media.json.

The clips are not kept in the repository. Each one is cut from Savant's public demo
footage with the ffmpeg command recorded in media.json: sources are downloaded to
data/ and checked against their pinned SHA-256, then derived clips are encoded in
dependency order into tests/fixtures/savant_compat/media/.

A derived clip whose bytes differ from its pin is kept and reported: x264 output
varies between ffmpeg builds, and run_acceptance.py checks the pin before a test
uses the clip.

Usage: python3 tests/apps/savant_compat/fetch_media.py [KEY ...]
"""

import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
MANIFEST = ROOT / "tests/fixtures/savant_compat/media.json"
MEDIA_DIR = "tests/fixtures/savant_compat/media/"


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def sources(entry):
    names = entry.get("derived_from", [])
    return [names] if isinstance(names, str) else names


class Builder:
    def __init__(self, media):
        self.media = media
        self.mismatched = []

    def ensure(self, key):
        entry = self.media[key]
        path = ROOT / entry["path"]
        if path.is_file() and ("sha256" not in entry or sha256(path) == entry["sha256"]):
            return path
        if "url" in entry:
            return self.download(entry, path)
        if "command" in entry:
            return self.derive(key, entry, path)
        raise SystemExit(f"{key}: {path} is missing and media.json says no way to make it")

    def download(self, entry, path):
        path.parent.mkdir(parents=True, exist_ok=True)
        partial = path.with_name(path.name + ".part")
        print(f"download {entry['url']}", flush=True)
        with (
            urllib.request.urlopen(entry["url"], timeout=60) as response,
            partial.open("wb") as out,
        ):
            shutil.copyfileobj(response, out)
        if "sha256" in entry and sha256(partial) != entry["sha256"]:
            partial.unlink()
            raise SystemExit(f"{entry['url']}: SHA-256 does not match media.json")
        partial.replace(path)
        return path

    def derive(self, key, entry, path):
        inputs = [self.ensure(name) for name in sources(entry)]
        with tempfile.TemporaryDirectory() as work:
            work = Path(work)
            for source in inputs:
                (work / source.name).symlink_to(source)
            print(f"encode {key}", flush=True)
            subprocess.run(
                entry["command"].replace("ffmpeg ", "ffmpeg -nostdin -loglevel error -y ", 1),
                shell=True,
                cwd=work,
                check=True,
            )
            output = work / Path(entry["path"]).name
            path.parent.mkdir(parents=True, exist_ok=True)
            shutil.move(str(output), path)
        if "sha256" in entry and sha256(path) != entry["sha256"]:
            self.mismatched.append(key)
        return path


def main(argv):
    media = json.loads(MANIFEST.read_text())
    keys = argv or [
        key for key, entry in media.items() if entry.get("path", "").startswith(MEDIA_DIR)
    ]
    builder = Builder(media)
    for key in keys:
        builder.ensure(key)
    for key in builder.mismatched:
        print(
            f"WARNING: {key} differs from its media.json pin (different ffmpeg build)",
            file=sys.stderr,
        )
    print(f"Savant test clips ready: {len(keys)}")


if __name__ == "__main__":
    main(sys.argv[1:])
