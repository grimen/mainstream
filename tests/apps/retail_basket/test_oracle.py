#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
import copy
import unittest

from run_acceptance import validate_retail

VALID = {
    "messages": [
        {
            "object": {
                "id": "1",
                "obj_prop": {"hasBasket": "hasBasket", "confidence": 0.95},
                "bbox": {
                    "topleftx": 930,
                    "toplefty": 500,
                    "bottomrightx": 1010,
                    "bottomrighty": 660,
                },
            },
            "event_des": {"type": "entry"},
        },
        {
            "object": {
                "id": "1",
                "obj_prop": {"hasBasket": "hasBasket", "confidence": 0.95},
                "bbox": {
                    "topleftx": 930,
                    "toplefty": 518,
                    "bottomrightx": 1010,
                    "bottomrighty": 678,
                },
            },
            "event_des": {"type": "entry"},
        },
    ],
    "app_output": "Frame Number = 0 Person Count = 1\nFrame Number = 1 Person Count = 1\nFrame Number = 2 Person Count = 1\nDeleting pipeline\n",
}


class OracleTest(unittest.TestCase):
    def test_tracked_basket_payload_passes(self):
        self.assertEqual([], validate_retail(VALID))

    def test_missing_retail_features_fail(self):
        for change in ("no_messages", "no_basket", "untracked", "wrong_class", "no_eos"):
            evidence = copy.deepcopy(VALID)
            if change == "no_messages":
                evidence["messages"] = []
            elif change == "no_basket":
                for message in evidence["messages"]:
                    message["object"]["obj_prop"]["hasBasket"] = "NoBasket"
            elif change == "untracked":
                for message in evidence["messages"]:
                    message["object"]["id"] = "0"
            elif change == "wrong_class":
                evidence["messages"][0]["event_des"]["type"] = "moving"
            else:
                evidence["app_output"] = "Frame Number = 0 Person Count = 0\n"
            with self.subTest(change=change):
                self.assertNotEqual([], validate_retail(evidence))


if __name__ == "__main__":
    unittest.main()
