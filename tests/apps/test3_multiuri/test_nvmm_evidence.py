#!/usr/bin/env python3
"""Contract tests for unmodified test3's portable NVMM acceptance record."""

import copy
import unittest

from verify_nvmm_evidence import verify

BASE = {
    "app_source": "src/apps/sample_apps/deepstream-test3/deepstream_test3_app.c",
    "mode": "uri",
    "app_exit_code": 0,
    "aggregate_eos": True,
    "sources": [
        {
            "id": 0,
            "frames": 10,
            "width": 640,
            "height": 480,
            "caps": "video/x-raw(memory:NVMM)",
            "memory": "DMABuf",
            "backing_verified": True,
            "clip_sha256": "a" * 64,
        },
        {
            "id": 1,
            "frames": 14,
            "width": 320,
            "height": 240,
            "caps": "video/x-raw(memory:NVMM)",
            "memory": "VAMemory",
            "backing_verified": True,
            "clip_sha256": "b" * 64,
        },
    ],
}


class EvidenceContract(unittest.TestCase):
    def test_uri_and_yaml_require_exact_frames_and_eos(self):
        self.assertEqual(verify(BASE), [])
        evidence = copy.deepcopy(BASE)
        evidence["mode"] = "yml"
        self.assertEqual(verify(evidence), [])
        evidence["sources"][1]["frames"] = 13
        self.assertTrue(verify(evidence))
        evidence["sources"][1]["frames"] = 14
        evidence["aggregate_eos"] = False
        self.assertTrue(verify(evidence))

    def test_rejects_false_caps_or_host_backing(self):
        for change in (
            {"caps": "video/x-raw"},
            {"memory": "SystemMemory"},
            {"memory": {}},
            {"backing_verified": False},
        ):
            evidence = copy.deepcopy(BASE)
            evidence["sources"][0].update(change)
            with self.subTest(change=change):
                self.assertTrue(verify(evidence))

    def test_rejects_missing_source_and_unverified_input(self):
        evidence = copy.deepcopy(BASE)
        evidence["sources"].pop()
        self.assertTrue(verify(evidence))
        evidence = copy.deepcopy(BASE)
        evidence["sources"][0]["clip_sha256"] = "unknown"
        self.assertTrue(verify(evidence))

    def test_perf_requires_loop_and_controlled_stop(self):
        evidence = copy.deepcopy(BASE)
        evidence.update(mode="perf", app_exit_code=124, aggregate_eos=False)
        evidence["sources"][0]["frames"] = 20
        evidence["sources"][1]["frames"] = 28
        self.assertEqual(verify(evidence), [])
        evidence["sources"][0]["frames"] = 10
        self.assertTrue(verify(evidence))
        evidence["sources"][0]["frames"] = 20
        evidence["aggregate_eos"] = True
        self.assertTrue(verify(evidence))

    def test_record_must_match_requested_mode_and_generated_clip_hashes(self):
        expected_hashes = {0: "a" * 64, 1: "b" * 64}
        self.assertEqual(verify(BASE, expected_mode="uri", expected_hashes=expected_hashes), [])
        self.assertTrue(verify(BASE, expected_mode="yml", expected_hashes=expected_hashes))
        evidence = copy.deepcopy(BASE)
        evidence["sources"][0]["clip_sha256"] = "c" * 64
        self.assertTrue(verify(evidence, expected_mode="uri", expected_hashes=expected_hashes))


if __name__ == "__main__":
    unittest.main()
