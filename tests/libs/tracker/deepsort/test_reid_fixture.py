#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""CPU-only contract for the original analytic RGB-mean ReID fixture."""

import sys
import unittest
from pathlib import Path

try:
    import numpy as np
    import onnx
    from onnx.reference import ReferenceEvaluator
except ImportError as exc:
    print(f"SKIP: CPU fixture validation requires numpy and onnx: {exc}")
    sys.exit(77)


class FixtureContract(unittest.TestCase):
    def test_structure_and_analytic_channel_means(self):
        model = onnx.load(Path(__file__).with_name("tiny_reid.onnx"))
        onnx.checker.check_model(model, full_check=True)
        self.assertEqual(len(model.graph.initializer), 0)
        self.assertEqual([x.name for x in model.graph.input], ["input"])
        self.assertEqual([x.name for x in model.graph.output], ["output"])
        self.assertEqual(
            [d.dim_value for d in model.graph.input[0].type.tensor_type.shape.dim],
            [1, 3, 32, 16],
        )
        runner = ReferenceEvaluator(model)
        # Unequal constant channels detect channel reordering. Spatial halves
        # detect returning one pixel or reducing the channel dimension.
        crop = np.empty((1, 3, 32, 16), dtype=np.float32)
        crop[:, 0] = 240
        crop[:, 1] = 20
        crop[:, 2, :16] = 40
        crop[:, 2, 16:] = 80
        outputs = runner.run(None, {"input": crop})
        self.assertEqual(len(outputs), 1)
        self.assertEqual(outputs[0].shape, (1, 3))
        np.testing.assert_array_equal(outputs[0], [[240, 20, 60]])
        # Red and blue identities must produce distinct, orthogonal vectors;
        # this is an analytic fixture, not a trained ReID accuracy claim.
        colors = []
        for channel in (0, 2):
            crop.fill(0)
            crop[:, channel] = 255
            colors.append(runner.run(None, {"input": crop})[0].ravel())
        self.assertEqual(float(np.dot(*colors)), 0)
        self.assertEqual(float(np.linalg.norm(colors[0])), 255)
        self.assertEqual(float(np.linalg.norm(colors[1])), 255)


if __name__ == "__main__":
    unittest.main()
