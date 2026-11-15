# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import unittest

import cv2
import numpy as np
import pysavantboost  # noqa: F401


class OpenCVIntegration(unittest.TestCase):
    def test_cupy_and_pytorch_share_the_gpu_runtime(self):
        import torch

        tensor = torch.arange(4, dtype=torch.float32, device="cuda")
        mat = cv2.cuda.GpuMat(np.full((2, 2), 3, dtype=np.float32))

        self.assertEqual(tensor.sum().item(), 6)
        self.assertTrue(np.all(mat.download() == 3))

    def test_gpu_mat_roi_upload_download_and_type(self):
        mat = cv2.cuda.GpuMat(4, 5, cv2.CV_8UC4, s=0)
        self.assertEqual(mat.size(), (5, 4))
        self.assertEqual(mat.channels(), 4)
        self.assertEqual(mat.type(), cv2.CV_8UC4)
        mat.rowRange(1, 3).colRange(2, 5).setTo((1, 2, 3, 255))
        downloaded = mat.download()
        self.assertTrue(np.all(downloaded[0] == 0))
        self.assertTrue(np.all(downloaded[1:3, 2:5] == [1, 2, 3, 255]))

    def test_resize_filter_and_masked_copy(self):
        source = cv2.cuda.GpuMat(np.full((8, 8, 4), 127, dtype=np.uint8))
        resized = cv2.cuda.resize(source, (4, 4))
        self.assertEqual(resized.size(), (4, 4))
        filter_ = cv2.cuda.createGaussianFilter(cv2.CV_8UC4, cv2.CV_8UC4, (3, 3), 1)
        filter_.apply(resized, resized)
        mask_array = np.ones((4, 4), dtype=np.uint8)
        mask_array[:, 2:] = 0
        mask = cv2.cuda.GpuMat(mask_array)
        masked = resized.copyTo(mask)
        self.assertEqual(masked.type(), cv2.CV_8UC4)
        downloaded = masked.download()
        self.assertTrue(np.all(downloaded[:, :2] != 0))
        self.assertTrue(np.all(downloaded[:, 2:] == 0))

    def test_warp_affine_keyword_matrix(self):
        source = cv2.cuda.GpuMat(np.full((4, 4, 4), 127, dtype=np.uint8))
        transformed = cv2.cuda.warpAffine(
            src=source,
            M=np.array([[1, 0, 1], [0, 1, 0]], dtype=np.float32),
            dsize=(4, 4),
            stream=cv2.cuda.Stream(),
        )
        self.assertEqual(transformed.size(), (4, 4))
        downloaded = transformed.download()
        self.assertTrue(np.all(downloaded[0, 0] == 0))
        self.assertTrue(np.all(downloaded[0, 1:] == 127))

    def test_alpha_comp_and_mog2(self):
        background = cv2.cuda.GpuMat(np.zeros((2, 2, 4), dtype=np.uint8))
        foreground = cv2.cuda.GpuMat(np.full((2, 2, 4), [255, 0, 0, 255], dtype=np.uint8))
        cv2.cuda.alphaComp(foreground, background, cv2.cuda.ALPHA_OVER, background)
        self.assertTrue(np.all(background.download() == [255, 0, 0, 255]))
        subtractor = cv2.cuda.createBackgroundSubtractorMOG2()
        self.assertEqual(subtractor.apply(background).channels(), 1)


if __name__ == "__main__":
    unittest.main()
