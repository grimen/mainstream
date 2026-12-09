"""Pins open source inputs independently of the optional AMD run."""

import hashlib
import json
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SAMPLE = ROOT / "src/apps/sample_apps/TritonBackendEnsemble"
MANIFEST = json.loads((ROOT / "tests/fixtures/triton_ensemble/manifest.json").read_text())


class SourceProvenance(unittest.TestCase):
    def test_public_config_hashes(self):
        for relative, expected in MANIFEST["source_config_sha256"].items():
            relative_path = (
                "triton_model_repo/" + relative if relative.endswith(".pbtxt") else relative
            )
            with self.subTest(path=relative_path):
                digest = hashlib.sha256((SAMPLE / relative_path).read_bytes()).hexdigest()
                self.assertEqual(digest, expected)

    def test_open_implementation_hashes(self):
        for relative, expected in MANIFEST["source_impl_sha256"].items():
            with self.subTest(path=relative):
                digest = hashlib.sha256((SAMPLE / relative).read_bytes()).hexdigest()
                self.assertEqual(digest, expected)


if __name__ == "__main__":
    unittest.main()
