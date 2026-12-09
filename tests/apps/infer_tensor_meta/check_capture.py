#!/usr/bin/env python3
"""Contract oracle for the unmodified tensor-meta sample's observer output."""

import argparse
import json
from pathlib import Path


def check(manifest, capture, stdout):
    events = [json.loads(line) for line in Path(capture).read_text().splitlines() if line]
    tensors = [event for event in events if event.get("kind") == "tensor"]
    objects = [event for event in events if event.get("kind") == "objects"]
    assert "End of stream" in Path(stdout).read_text(), "sample did not reach EOS"
    assert objects and max(event["count"] for event in objects) > 0, "no app-parsed objects"
    for stage in manifest["stages"]:
        matching = [
            event
            for event in tensors
            if event.get("gie_id") == stage["gie_id"] and event.get("scope") == stage["scope"]
        ]
        assert matching, f"missing tensor metadata for GIE {stage['gie_id']}"
        for layer in stage["layers"]:
            assert any(layer == found for event in matching for found in event["layers"]), (
                f"missing layer/dimensions for GIE {stage['gie_id']}: {layer}"
            )
        if stage["gie_id"] != 1:
            assert any(event.get("labels", {}).get(str(stage["gie_id"])) for event in objects), (
                f"missing SGIE {stage['gie_id']} classifier labels"
            )


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("manifest", type=Path)
    parser.add_argument("capture", type=Path)
    parser.add_argument("stdout", type=Path)
    args = parser.parse_args()
    check(json.loads(args.manifest.read_text()), args.capture, args.stdout)


if __name__ == "__main__":
    main()
