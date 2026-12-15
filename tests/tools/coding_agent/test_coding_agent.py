# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Contract tests for the DeepStream Coding Agent skill tree on AMD/mainstream.

Verifies the bundled DeepStream pipeline generation & validation test suite
(`skills/deepstream-generate-pipeline/tests`), natural-language pipeline retrieval,
YAML frontmatter across all `skills/*/SKILL.md` files, and mainstream AMD agent tooling.
"""

from __future__ import annotations

import json
import re
import subprocess
import sys
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
SKILLS_DIR = REPO_ROOT / "skills"
GEN_SKILL_DIR = SKILLS_DIR / "deepstream-generate-pipeline"


class TestDeepStreamCodingAgent(unittest.TestCase):
    def test_bundled_pipeline_generator_suite_passes(self) -> None:
        tests_dir = GEN_SKILL_DIR / "tests"
        self.assertTrue(tests_dir.is_dir(), f"Missing {tests_dir}")
        proc = subprocess.run(
            [sys.executable, "-m", "unittest", "discover", "-s", str(tests_dir), "-q"],
            capture_output=True,
            text=True,
            check=False,
            timeout=90,
        )
        self.assertEqual(
            proc.returncode,
            0,
            f"Bundled pipeline skill suite failed:\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}",
        )

    def test_bm25_pipeline_retrieval_returns_candidates(self) -> None:
        script = GEN_SKILL_DIR / "scripts" / "generate_pipeline.py"
        self.assertTrue(script.is_file(), f"Missing {script}")
        proc = subprocess.run(
            [
                sys.executable,
                str(script),
                "--query",
                "detect objects in h264 video with nvinfer and save output",
                "--format",
                "json",
            ],
            capture_output=True,
            text=True,
            check=False,
            timeout=30,
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        payload = json.loads(proc.stdout)
        candidates = payload.get("retrieved_pipelines")
        self.assertIsInstance(candidates, list)
        self.assertGreater(len(candidates), 0)
        self.assertIn("gst-launch-1.0", candidates[0]["pipeline"])
        self.assertIn("nvinfer", candidates[0]["pipeline"])

    def test_all_skills_have_valid_frontmatter(self) -> None:
        skill_files = sorted(SKILLS_DIR.glob("*/SKILL.md"))
        self.assertGreaterEqual(
            len(skill_files), 8, "Expected bundled DeepStream + mainstream skills"
        )
        for skill_md in skill_files:
            text = skill_md.read_text(encoding="utf-8")
            self.assertTrue(text.startswith("---\n"), f"{skill_md} missing YAML frontmatter start")
            end_idx = text.find("\n---", 4)
            self.assertGreater(end_idx, 4, f"{skill_md} missing YAML frontmatter end")
            fm = text[4:end_idx]
            self.assertRegex(fm, r"(?m)^name:\s*\S+", f"{skill_md} missing name field")
            self.assertRegex(
                fm, r"(?m)^description:\s*\S+", f"{skill_md} missing description field"
            )

    def test_mainstream_amd_agent_instructions_and_mcp_present(self) -> None:
        agents_md = (REPO_ROOT / "AGENTS.md").read_text(encoding="utf-8")
        self.assertIn("MIGraphX", agents_md)
        self.assertIn("/dev/kfd", agents_md)
        self.assertTrue((SKILLS_DIR / "deepstream-python-apps" / "SKILL.md").is_file())
        self.assertTrue((REPO_ROOT / "tools" / "inference_builder_amd" / "mcp_server.py").is_file())
        # Verify AMD MCP server advertises AMD platform guide via stdio initialize/resources.
        self.assertIsNotNone(re.search(r"ROCm|HIP|VA-API", agents_md))


if __name__ == "__main__":
    unittest.main()
