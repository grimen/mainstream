#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import argparse
import configparser
import json
import subprocess
from pathlib import Path

EXPECTED_ISSUES = {
    *range(890, 905),
    *range(912, 918),
    919,
    *range(920, 940),
}
SUPPORTED_KINDS = {
    "aws_kinesis",
    "embedded",
    "external",
    "buffer_adapter",
    "bypass_model",
    "conditional",
    "face_reid",
    "kafka_redis",
    "key_value_api",
    "meta_merge",
    "mjpeg_usb_cam",
    "multiple_gige",
    "multiple_rtsp",
    "original_resolution",
    "pipeline_watchdog",
    "retina_rtsp_rtcp_sr",
    "router",
    "rtsp_cam_compatibility_test",
    "scene_change",
    "source_adapter_with_json_metadata",
    "telemetry",
}


def git(repo, *args):
    result = subprocess.run(
        ["git", "-C", str(repo), *args],
        check=True,
        capture_output=True,
        text=True,
    )
    return result.stdout.strip()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path, required=True)
    args = parser.parse_args()
    repo = args.repo.resolve()
    catalog = json.loads((repo / "tests/fixtures/issue_911/catalog.json").read_text())
    source = catalog["source_path"]
    pin = catalog["source_pin"]

    modules = configparser.ConfigParser()
    modules.read(repo / ".gitmodules")
    section = f'submodule "{source}"'
    assert section in modules, f"missing submodule section {section}"
    assert modules[section]["path"] == source
    assert modules[section]["url"] == catalog["source_url"]
    entry = git(repo, "ls-files", "--stage", "--", source)
    assert entry == f"160000 {pin} 0\t{source}", f"unexpected source pin: {entry}"

    checkout = repo / source
    assert git(checkout, "rev-parse", "HEAD") == pin
    assert not git(checkout, "status", "--porcelain"), "canonical application tree is modified"
    assert set(catalog["variants"]) == {
        path.name for path in (checkout / "samples").iterdir() if path.is_dir()
    } - {"assets", "nvarguscamerasrc"}
    issues = set()
    for name, spec in catalog["variants"].items():
        issues.add(spec["issue"])
        sample = checkout / "samples" / name
        configs = spec["config"] if isinstance(spec["config"], list) else [spec["config"]]
        for config in configs:
            assert (sample / config).is_file(), f"{name}: missing canonical file {config}"
        assert spec["evidence"].strip(), f"{name}: no app-specific evidence requirement"
        if spec.get("unsupported"):
            assert spec["reason"].strip(), f"{name}: unsupported path needs a reason"
            continue
        assert spec.get("kind") in SUPPORTED_KINDS, f"{name}: no launcher implemented"
        assert any(
            spec.get(field)
            for field in ("labels", "attributes", "log_patterns", "artifacts", "dimensions")
        ), f"{name}: no application-specific output oracle"
        assert spec.get("min_frames", 1) > 0, f"{name}: output frame count required"
    assert issues == EXPECTED_ISSUES, f"incomplete application catalog: {issues}"
    assert len(issues) == 42
    print(f"ISSUE_911_SOURCE pin={pin} applications={len(issues)}")


if __name__ == "__main__":
    main()
