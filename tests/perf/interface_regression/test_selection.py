# SPDX-License-Identifier: Apache-2.0
import unittest

from collect_pair import validate_selection


class SelectionTests(unittest.TestCase):
    def test_exact_requested_interfaces_are_accepted(self):
        validate_selection(["meta::copy"], {"meta::copy", "meta::acquire"})

    def test_misspelled_selection_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "unknown interface"):
            validate_selection(["meta::meta::copy"], {"meta::copy"})
