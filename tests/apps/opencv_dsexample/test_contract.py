"""Contract expectations fixed before the acceptance implementation."""

import copy
import json
import unittest
from pathlib import Path

from measure import measure_rgba
from verify import evaluate

MANIFEST = json.loads((Path(__file__).parents[2] / 'fixtures/opencv_dsexample/manifest.json').read_text())
PINNED = copy.deepcopy(MANIFEST)
PINNED['model_sha256'] = 'a' * 64
VALID = {
    'app_source_sha256': MANIFEST['app_source_sha256'],
    'config_sha256': MANIFEST['config_sha256'],
    'clip_sha256': MANIFEST['clip_sha256'],
    'model_sha256': 'a' * 64,
    'app_exit_code': 0,
    'eos': True,
    'detected_boxes': 1,
    'opencv_variant': True,
    'blur_objects': True,
    'full_frame': False,
    'inside_variance_ratio': 0.4,
    'inside_mean_abs_delta': 12.0,
    'outside_mean_abs_delta': 1.0,
    'frames': 3,
    'pixel_probe': 'pre-and-post-dsexample-rgba',
    'pixel_channel_scale': 255,
}


class ContractTest(unittest.TestCase):
    def test_accepted_evidence(self):
        self.assertEqual([], evaluate(PINNED, VALID))

    def test_eos_and_detections_without_pixel_change_fail(self):
        evidence = copy.deepcopy(VALID)
        evidence['inside_variance_ratio'] = 1.0
        evidence['inside_mean_abs_delta'] = 0.0
        self.assertTrue(evaluate(PINNED, evidence))

    def test_outside_pixel_change_fails(self):
        evidence = copy.deepcopy(VALID)
        evidence['outside_mean_abs_delta'] = 10.0
        self.assertTrue(evaluate(PINNED, evidence))

    def test_non_opencv_or_missing_model_fails(self):
        for key, value in [('opencv_variant', False), ('model_sha256', None),
                           ('pixel_probe', 'log-only')]:
            evidence = copy.deepcopy(VALID)
            evidence[key] = value
            self.assertTrue(evaluate(PINNED, evidence), key)

    def test_normalized_pixel_metric_scale_fails(self):
        evidence = copy.deepcopy(VALID)
        evidence['pixel_channel_scale'] = 1
        self.assertTrue(evaluate(PINNED, evidence))

    def test_nonfinite_pixel_metric_fails(self):
        evidence = copy.deepcopy(VALID)
        evidence['inside_variance_ratio'] = float('nan')
        self.assertTrue(evaluate(PINNED, evidence))

    def test_unpinned_model_fails(self):
        unpinned = copy.deepcopy(MANIFEST)
        unpinned['model_sha256'] = None
        errors = evaluate(unpinned, VALID)
        self.assertIn('manifest has no pinned detector hash', errors)
        self.assertTrue(evaluate(MANIFEST, VALID))

    def test_wrong_fixture_hash_fails(self):
        evidence = copy.deepcopy(VALID)
        evidence['clip_sha256'] = '0' * 64
        self.assertTrue(evaluate(PINNED, evidence))

    def _frame(self, width, height, paint):
        buf = bytearray(width * height * 4)
        for y in range(height):
            for x in range(width):
                red, green, blue = paint(x, y)
                offset = (y * width + x) * 4
                buf[offset:offset + 4] = bytes((red, green, blue, 255))
        return bytes(buf)

    def test_border_ring_is_not_the_interior(self):
        width = height = 40
        pre = self._frame(width, height, lambda x, y: (200 if (x + y) % 2 else 20, 40, 20))
        post = bytearray(pre)
        for y in range(8, 28):
            for x in range(8, 28):
                interior = 12 <= x < 24 and 12 <= y < 24
                if interior:
                    continue
                offset = (y * width + x) * 4
                post[offset:offset + 3] = bytes((255, 255, 255))
        metrics = measure_rgba(pre, bytes(post), width, height,
                               [{'left': 8, 'top': 8, 'width': 20, 'height': 20}])
        self.assertEqual(metrics['inside_mean_abs_delta'], 0.0)
        self.assertEqual(metrics['outside_mean_abs_delta'], 0.0)
        self.assertEqual(metrics['pixel_channel_scale'], 255)
        evidence = copy.deepcopy(VALID)
        evidence.update(metrics)
        self.assertTrue(evaluate(PINNED, evidence))

    def test_inside_blur_keeps_outside_pixels(self):
        width = height = 40

        def paint(x, y):
            return (200 if (x + y) % 2 else 20, 30, 30)

        pre = self._frame(width, height, paint)
        post = bytearray(pre)
        for y in range(12, 24):
            for x in range(12, 24):
                offset = (y * width + x) * 4
                post[offset:offset + 3] = bytes((110, 30, 30))
        metrics = measure_rgba(pre, bytes(post), width, height,
                               [{'left': 8, 'top': 8, 'width': 20, 'height': 20}])
        self.assertLessEqual(metrics['inside_variance_ratio'], 0.65)
        self.assertGreaterEqual(metrics['inside_mean_abs_delta'], 5.0)
        self.assertLessEqual(metrics['outside_mean_abs_delta'], 5.0)
        evidence = copy.deepcopy(VALID)
        evidence.update(metrics)
        self.assertEqual([], evaluate(PINNED, evidence))


if __name__ == '__main__':
    unittest.main()
