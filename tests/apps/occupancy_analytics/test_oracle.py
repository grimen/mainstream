#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
import copy
import unittest

from run_acceptance import validate_messages

VALID = {
    "messages": [
        {"source": 0, "entry": 0, "exit": 0, "occupancy": 0, "event": "entry"},
        {"source": 0, "entry": 1, "exit": 0, "occupancy": 1, "event": "entry"},
        {"source": 0, "entry": 1, "exit": 1, "occupancy": 0, "event": "entry"},
    ],
    "app_output": "Returned, stopping playback\nDeleting pipeline\n",
}


class OracleTest(unittest.TestCase):
    def test_entry_exit_and_occupancy_pass(self):
        self.assertEqual([], validate_messages(VALID))

    def test_missing_crossings_or_transition_fail(self):
        for change in ("no_messages", "no_entry", "no_exit", "no_return_to_zero", "eos_only"):
            evidence = copy.deepcopy(VALID)
            if change == "no_messages":
                evidence["messages"] = []
            elif change == "eos_only":
                evidence["messages"] = []
                evidence["app_output"] += "\nEnd of stream\n"
            elif change == "no_entry":
                for message in evidence["messages"]:
                    message["entry"] = 0
            elif change == "no_exit":
                for message in evidence["messages"]:
                    message["exit"] = 0
            else:
                evidence["messages"] = evidence["messages"][:2]
            with self.subTest(change=change):
                self.assertNotEqual([], validate_messages(evidence))


if __name__ == "__main__":
    unittest.main()
