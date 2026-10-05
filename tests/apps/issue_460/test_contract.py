"""Two-variant YOLO expectations fixed before the #460 verifier implementation."""
import copy
import json
import unittest
from pathlib import Path

from verify import evaluate

MANIFEST = json.loads((Path(__file__).parents[2] / 'fixtures/issue_460/manifest.json').read_text())
PINNED = copy.deepcopy(MANIFEST)
PINNED['model_sha256'] = 'a' * 64
BOX = [100.0, 80.0, 90.0, 150.0]
VALID = {
    'clip_sha256': MANIFEST['clip_sha256'],
    'model_sha256': 'a' * 64,
    'app_config_sha256': MANIFEST['app_config_sha256'],
    'triton_config_sha256': MANIFEST['triton_config_sha256'],
    'nvinfer_config_sha256': MANIFEST['nvinfer_config_sha256'],
    'triton_processor_sha256': MANIFEST['triton_processor_sha256'],
    'nvinfer_parser_sha256': MANIFEST['nvinfer_parser_sha256'],
    'triton_model_config_sha256': MANIFEST['triton_model_config_sha256'],
    'variants': {
        'nvinferserver': {'exit_code': 0, 'eos': True, 'component': 'nvdsinferserver_custom_impl_yolo',
                           'detections': [{'frame': 1, 'class': 'person', 'box': BOX}]},
        'nvinfer': {'exit_code': 0, 'eos': True, 'component': 'nvdsinfer_custom_impl_yolo',
                    'detections': [{'frame': 1, 'class': 'person', 'box': [102.0, 81.0, 90.0, 150.0]}]},
    },
    'app_binary_kind': 'real-deepstream-app',
    'metadata_probe': 'per-frame-detection-box-and-class',
}


class ContractTest(unittest.TestCase):
    def test_two_valid_variants(self):
        self.assertEqual([], evaluate(PINNED, VALID))

    def test_one_variant_is_insufficient(self):
        evidence = copy.deepcopy(VALID)
        del evidence['variants']['nvinfer']
        self.assertTrue(evaluate(PINNED, evidence))

    def test_eos_without_detection_fails(self):
        evidence = copy.deepcopy(VALID)
        evidence['variants']['nvinferserver']['detections'] = []
        self.assertTrue(evaluate(PINNED, evidence))

    def test_mismatched_class_or_box_fails(self):
        for key, value in [('class', 'car'), ('box', [300.0, 80.0, 90.0, 150.0])]:
            evidence = copy.deepcopy(VALID)
            evidence['variants']['nvinfer']['detections'][0][key] = value
            self.assertTrue(evaluate(PINNED, evidence), key)

    def test_wrong_frame_or_invalid_box_fails(self):
        for key, value in [('frame', 7), ('box', [float('nan'), 80.0, 90.0, 150.0])]:
            evidence = copy.deepcopy(VALID)
            evidence['variants']['nvinfer']['detections'][0][key] = value
            self.assertTrue(evaluate(PINNED, evidence), key)

    def test_no_model_or_wrong_component_fails(self):
        self.assertTrue(evaluate(MANIFEST, VALID))
        evidence = copy.deepcopy(VALID)
        evidence['variants']['nvinfer']['component'] = 'nvdsinferserver_custom_impl_yolo'
        self.assertTrue(evaluate(PINNED, evidence))

    def test_wrong_fixture_hash_fails(self):
        evidence = copy.deepcopy(VALID)
        evidence['clip_sha256'] = '0' * 64
        self.assertTrue(evaluate(PINNED, evidence))


if __name__ == '__main__':
    unittest.main()
