#!/usr/bin/env python3
"""CPU contract for the custom-tile gap oracle. No device."""

import unittest

import harness


class Issue461Contract(unittest.TestCase):
    def test_cpu_check(self):
        harness.cpu_check()

    def test_default_two_column_grid_has_no_gap(self):
        self.assertTrue(harness.default_grid_covers_full_canvas())

    def test_split_batches_prove_each_rectangle_and_the_gap(self):
        red = (81, 90, 240)
        lime = (145, 54, 34)
        frames = []
        for norm, colour in zip(harness.TILES, (red, lime)):
            ox, oy, tw, th = harness.tile_box(norm)
            frames.append(harness.paint_nv12([(ox, oy, tw, th, colour)]))
        found, same = harness.prove_tiles(frames, (red, lime))
        self.assertEqual(found, [0, 1])
        self.assertIsNone(same)
        together = harness.paint_nv12(
            [
                (*harness.tile_box(norm), colour)
                for norm, colour in zip(harness.TILES, (red, lime))
            ]
        )
        found, same = harness.prove_tiles([together], (red, lime))
        self.assertEqual(same, 0)

    def test_gap_windows_sit_inside_the_default_grid_and_outside_custom_tiles(self):
        boxes = [harness.tile_box(tile) for tile in harness.TILES]
        for x, y, ww, hh in harness.GAP_WINDOWS:
            for px in (x, x + ww - 1):
                for py in (y, y + hh - 1):
                    self.assertGreaterEqual(px, 0)
                    self.assertGreaterEqual(py, 0)
                    self.assertLess(px, harness.CANVAS_W)
                    self.assertLess(py, harness.CANVAS_H)
                    for ox, oy, tw, th in boxes:
                        self.assertFalse(ox <= px < ox + tw and oy <= py < oy + th)


if __name__ == "__main__":
    unittest.main()
