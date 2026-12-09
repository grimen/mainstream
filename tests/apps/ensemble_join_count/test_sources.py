"""The TritonBackendEnsemble sample app, config, and processor stay unmodified."""

from __future__ import annotations

import hashlib
import json
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SAMPLE = ROOT / "src/apps/sample_apps/TritonBackendEnsemble"
MANIFEST = json.loads((ROOT / "tests/fixtures/triton_ensemble/manifest.json").read_text(encoding="utf-8"))


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


class UnmodifiedSources(unittest.TestCase):
    def test_configs_match_the_pinned_manifest(self):
        for relative, expected in MANIFEST["source_config_sha256"].items():
            path = SAMPLE / (
                "triton_model_repo/" + relative if relative.endswith(".pbtxt") else relative
            )
            self.assertEqual(digest(path), expected, relative)

    def test_processor_and_backend_sources_match_the_pinned_manifest(self):
        for relative, expected in MANIFEST["source_impl_sha256"].items():
            self.assertEqual(digest(SAMPLE / relative), expected, relative)


if __name__ == "__main__":
    unittest.main()
