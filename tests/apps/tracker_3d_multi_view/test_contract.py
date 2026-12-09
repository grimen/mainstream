"""Contract-first checks from the four-camera MV3DT issue and open sample schema."""
import copy
import os
import subprocess
import sys
import unittest
from pathlib import Path

from verify import evaluate

MANIFEST = {
    'camera_ids': ['Camera1', 'Camera2', 'Camera3', 'Camera4'],
    'minimum_fused_cameras': 2,
    'world_xy_tolerance': 1.35,
    'dataset_sha256': 'a' * 64,
    'detector_sha256': 'b' * 64,
    'pose_model_sha256': 'c' * 64,
}
VALID = {
    'sample_path': 'unmodified-deepstream-test5-app',
    'detector_sha256': 'b' * 64,
    'pose_model_sha256': 'c' * 64,
    'dataset_sha256': 'a' * 64,
    'app_exit_code': 0,
    'stream_eos': {camera: True for camera in MANIFEST['camera_ids']},
    'broker_transport': 'kafka-local',
    'broker_topic': 'mv3dt',
    'decoded_frames': [
        {'id': '10', 'sensorId': 'Camera1', 'objects': [{'id': '42', 'type': 'person', 'bbox3d': {'coordinates': [1.0, 2.0, 0.5]}}]},
        {'id': '10', 'sensorId': 'Camera2', 'objects': [{'id': '42', 'type': 'person', 'bbox3d': {'coordinates': [1.2, 2.2, 0.5]}}]},
        {'id': '10', 'sensorId': 'Camera3', 'objects': []},
        {'id': '10', 'sensorId': 'Camera4', 'objects': []},
    ],
}


class ContractTest(unittest.TestCase):
    def test_fused_3d_track_and_four_eos_pass(self):
        self.assertEqual([], evaluate(MANIFEST, VALID))

    def test_2d_ids_or_no_kafka_message_fail(self):
        for change in ('no_messages', 'no_3d', 'different_ids', 'wrong_topic'):
            evidence = copy.deepcopy(VALID)
            if change == 'no_messages':
                evidence['decoded_frames'] = []
            elif change == 'no_3d':
                for frame in evidence['decoded_frames']:
                    for obj in frame['objects']:
                        obj.pop('bbox3d')
            elif change == 'different_ids':
                evidence['decoded_frames'][1]['objects'][0]['id'] = '91'
            else:
                evidence['broker_topic'] = 'other'
            self.assertTrue(evaluate(MANIFEST, evidence), change)

    def test_malformed_bbox3d_fails_as_oracle_error(self):
        evidence = copy.deepcopy(VALID)
        evidence['decoded_frames'][0]['objects'][0]['bbox3d'] = None
        self.assertTrue(evaluate(MANIFEST, evidence))

    def test_missing_eos_or_camera_fail(self):
        for change in ('missing', 'false'):
            evidence = copy.deepcopy(VALID)
            if change == 'missing':
                del evidence['stream_eos']['Camera4']
            else:
                evidence['stream_eos']['Camera4'] = False
            self.assertTrue(evaluate(MANIFEST, evidence), change)

    def test_asynchronous_or_unrelated_person_fails(self):
        for change in ('different_frame', 'far_apart', 'not_person'):
            evidence = copy.deepcopy(VALID)
            second = evidence['decoded_frames'][1]
            if change == 'different_frame':
                second['id'] = '11'
            elif change == 'far_apart':
                second['objects'][0]['bbox3d']['coordinates'][0] = 20.0
            else:
                second['objects'][0]['type'] = 'vehicle'
            self.assertTrue(evaluate(MANIFEST, evidence), change)

    def test_explicit_amd_opt_in_fails_before_app_launch(self):
        env = {**os.environ, 'TRACKER_3D_MULTI_VIEW_ENABLE_AMD': '1'}
        result = subprocess.run([sys.executable, str(Path(__file__).with_name('run_acceptance.py'))],
                                capture_output=True, text=True, env=env, check=False)
        self.assertNotEqual(0, result.returncode)
        self.assertIn('no app launched', result.stderr)

    def test_unpinned_or_nonfinite_fails(self):
        manifest = copy.deepcopy(MANIFEST)
        manifest['detector_sha256'] = None
        self.assertTrue(evaluate(manifest, VALID))
        evidence = copy.deepcopy(VALID)
        evidence['pose_model_sha256'] = 'd' * 64
        self.assertTrue(evaluate(MANIFEST, evidence))
        evidence = copy.deepcopy(VALID)
        evidence['decoded_frames'][0]['objects'][0]['bbox3d']['coordinates'][0] = float('nan')
        self.assertTrue(evaluate(MANIFEST, evidence))


if __name__ == '__main__':
    unittest.main()
