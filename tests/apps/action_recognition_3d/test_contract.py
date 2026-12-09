"""Expectations fixed from the shipped 3D config and public app contract."""
import copy
import json
import unittest
from pathlib import Path

from verify import evaluate

MANIFEST = json.loads((Path(__file__).parents[2] / 'fixtures/action_recognition_3d/manifest.json').read_text())
PINNED = copy.deepcopy(MANIFEST)
PINNED['model_sha256'] = 'a' * 64
VALID = {
    'app_source_sha256': MANIFEST['app_source_sha256'],
    'parser_source_sha256': MANIFEST['parser_source_sha256'],
    'app_header_sha256': MANIFEST['app_header_sha256'],
    'app_config_sha256': MANIFEST['app_config_sha256'],
    'preprocess_config_sha256': MANIFEST['preprocess_config_sha256'],
    'infer_config_sha256': MANIFEST['infer_config_sha256'],
    'clip_sha256': MANIFEST['clip_sha256'],
    'model_sha256': 'a' * 64,
    'app_exit_code': 0,
    'app_binary_kind': 'real-runtime',
    'eos': True,
    'pipeline': ['uridecodebin', 'nvstreammux', 'nvdspreprocess', 'nvinfer', 'fakesink'],
    'preprocess_library': 'CustomSequenceTensorPreparation',
    'tensor_name': 'input_rgb',
    'tensor_shape': [4, 3, 32, 224, 224],
    'tensor_frame_index': 31,
    'first_label_frame_by_roi': {'0': 31, '1': 31, '2': 31, '3': 31},
    'labels_by_roi': {'0': 'walk', '1': 'walk', '2': 'walk', '3': 'walk'},
    'observed_frames_by_roi': {'0': 40, '1': 40, '2': 40, '3': 40},
    'metadata_probe': 'preprocess-tensor-and-classifier-per-roi',
}


class ContractTest(unittest.TestCase):
    def test_valid_temporal_evidence(self):
        self.assertEqual([], evaluate(PINNED, VALID))

    def test_eos_and_labels_without_tensor_fail(self):
        evidence = copy.deepcopy(VALID)
        del evidence['tensor_shape']
        self.assertTrue(evaluate(PINNED, evidence))

    def test_early_tensor_or_label_fails(self):
        for key, value in [('tensor_frame_index', 30), ('first_label_frame_by_roi', {'0': 30, '1': 31, '2': 31, '3': 31})]:
            evidence = copy.deepcopy(VALID)
            evidence[key] = value
            self.assertTrue(evaluate(PINNED, evidence), key)

    def test_label_before_tensor_or_after_eos_fails(self):
        for label_index in (30, 40):
            evidence = copy.deepcopy(VALID)
            evidence['tensor_frame_index'] = 35
            evidence['first_label_frame_by_roi']['0'] = label_index
            self.assertTrue(evaluate(PINNED, evidence))

    def test_wrong_shape_or_missing_roi_fails(self):
        for key, value in [('tensor_shape', [4, 3, 16, 224, 224]),
                           ('labels_by_roi', {'0': 'walk', '1': 'walk', '2': 'walk'})]:
            evidence = copy.deepcopy(VALID)
            evidence[key] = value
            self.assertTrue(evaluate(PINNED, evidence), key)

    def test_ds3d_substitution_or_unpinned_model_fails(self):
        evidence = copy.deepcopy(VALID)
        evidence['pipeline'] = ['nvds3dfilter', 'nvinfer']
        self.assertTrue(evaluate(PINNED, evidence))
        self.assertTrue(evaluate(MANIFEST, VALID))

    def test_wrong_label_fails(self):
        evidence = copy.deepcopy(VALID)
        evidence['labels_by_roi']['0'] = 'run'
        self.assertTrue(evaluate(PINNED, evidence))


if __name__ == '__main__':
    unittest.main()
