#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""CPU contract for the upstream three-source tile oracle. No device."""

import unittest

import harness


class CustomTileContract(unittest.TestCase):
    def test_cpu_check(self):
        harness.cpu_check()

    def test_default_two_column_grid_has_no_gap(self):
        self.assertTrue(harness.default_grid_covers_full_canvas())

    def test_each_upstream_rectangle_is_proven(self):
        sources = ((81, 90, 240), (145, 54, 34), (32, 90, 180))
        boxes = []
        for norm, colour in zip(harness.TILES, sources):
            ox, oy, tw, th = harness.tile_box(norm)
            boxes.append((ox, oy, tw, th, colour))
        found, same = harness.prove_tiles([harness.paint_nv12(boxes)], sources)
        self.assertEqual(found, [0, 0, 0])
        self.assertEqual(same, 0)

    def test_missing_source_is_rejected(self):
        sources = ((81, 90, 240), (145, 54, 34), (32, 90, 180))
        boxes = []
        for norm, colour in zip(harness.TILES[:2], sources[:2]):
            ox, oy, tw, th = harness.tile_box(norm)
            boxes.append((ox, oy, tw, th, colour))
        with self.assertRaises(RuntimeError):
            harness.prove_tiles([harness.paint_nv12(boxes)], sources)


if __name__ == "__main__":
    unittest.main()
