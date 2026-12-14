# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import unittest

import numpy as np
import pyds
import pysavantboost


class PortableSavantBoost(unittest.TestCase):
    def test_nms_suppresses_only_overlapping_boxes(self):
        boxes = np.array(
            [
                [50, 50, 40, 40, 25, 0.9],
                [52, 50, 40, 40, 25, 0.8],
                [200, 200, 30, 30, 0, 0.7],
                [50, 50, 40, 40, 25, 0.1],
            ],
            dtype=np.float32,
        )
        result = pysavantboost.nms(boxes, 0.5, 0.4, 70)
        self.assertEqual(result.shape, (2, 6))
        np.testing.assert_allclose(result[:, 5], [0.9, 0.7])

    def test_nms_honors_confidence_and_top_k(self):
        boxes = np.array(
            [
                [index * 100, 50, 20, 20, 0, confidence]
                for index, confidence in enumerate([0.8, 0.9, 0.2])
            ],
            dtype=np.float32,
        )
        result = pysavantboost.nms(boxes, 0.5, 0.4, 1)
        self.assertEqual(result.shape, (1, 6))
        self.assertEqual(float(result[0, 0]), 100)

    def test_rotated_box_round_trips_through_pyds_object_metadata(self):
        buffer = pyds._test_gst_buffer_with_batch(1)
        try:
            batch = pyds.gst_buffer_get_nvds_batch_meta(buffer)
            obj = pyds.nvds_acquire_obj_meta_from_pool(batch)
            expected = pysavantboost.NvRBboxCoords()
            expected.x_center = 120.5
            expected.y_center = 80.25
            expected.width = 42.0
            expected.height = 18.0
            expected.angle = 27.5

            pysavantboost.add_rbbox_to_object_meta(batch, obj, expected)
            actual = pysavantboost.get_rbbox(obj)

            self.assertAlmostEqual(actual.x_center, expected.x_center)
            self.assertAlmostEqual(actual.y_center, expected.y_center)
            self.assertAlmostEqual(actual.width, expected.width)
            self.assertAlmostEqual(actual.height, expected.height)
            self.assertAlmostEqual(actual.angle, expected.angle)
        finally:
            pyds._test_gst_buffer_unref(buffer)

    def test_nms_rejects_bad_shape_and_empty_rbbox_raises(self):
        with self.assertRaises(ValueError):
            pysavantboost.nms(np.zeros((2, 5), dtype=np.float32), 0.5, 0.4, 10)
        buffer = pyds._test_gst_buffer_with_batch(1)
        try:
            batch = pyds.gst_buffer_get_nvds_batch_meta(buffer)
            obj = pyds.nvds_acquire_obj_meta_from_pool(batch)
            with self.assertRaises(RuntimeError):
                pysavantboost.get_rbbox(obj)
        finally:
            pyds._test_gst_buffer_unref(buffer)

    def test_pyds_cuda_memory_validation_and_host_staging(self):
        bare = pyds._test_gst_buffer_with_batch(1)
        try:
            with self.assertRaises(RuntimeError):
                pysavantboost.PyDSCudaMemory(bare, 0)
        finally:
            pyds._test_gst_buffer_unref(bare)

        hbuf = pyds._test_gst_buffer_with_surface(16, 8)
        try:
            with self.assertRaises(ValueError):
                pysavantboost.PyDSCudaMemory(hbuf, 99)
            mem = pysavantboost.PyDSCudaMemory(hbuf, 0)
            self.assertEqual(mem.width, 16)
            self.assertEqual(mem.height, 8)
            self.assertGreater(mem.size, 0)
            self.assertGreaterEqual(mem.pitch, 16 * 4)
            try:
                import cupy.cuda.runtime  # noqa: F401
            except ImportError:
                pass
            else:
                ptr1 = mem.GetMapCudaPtr()
                ptr2 = mem.GetMapCudaPtr()
                self.assertGreater(ptr1, 0)
                self.assertEqual(ptr1, ptr2)
                mem.UnMapCudaPtr()
        finally:
            pyds._test_gst_buffer_unref(hbuf)


if __name__ == "__main__":
    unittest.main()
