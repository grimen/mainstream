"""#464 acceptance expectations fixed from the sample's public JSON contract."""
import copy
import json
import unittest
from pathlib import Path

from verify import evaluate

MANIFEST = json.loads((Path(__file__).parents[2] / 'fixtures/issue_464/manifest.json').read_text())
PINNED = copy.deepcopy(MANIFEST)
PINNED['peoplenet_sha256'] = 'a' * 64
PINNED['bodypose3dnet_sha256'] = 'b' * 64
POSE = [100.0, 200.0, 300.0, 0.9] * 34
VALID = {
    'clip_sha256': MANIFEST['clip_sha256'],
    'app_source_sha256': MANIFEST['app_source_sha256'],
    'peoplenet_config_sha256': MANIFEST['peoplenet_config_sha256'],
    'bodypose_config_sha256': MANIFEST['bodypose_config_sha256'],
    'pose_input_impl_sha256': MANIFEST['pose_input_impl_sha256'],
    'msg_payload_impl_sha256': MANIFEST['msg_payload_impl_sha256'],
    'peoplenet_sha256': 'a' * 64,
    'bodypose3dnet_sha256': 'b' * 64,
    'app_binary_kind': 'real-unmodified-bodypose-app',
    'app_exit_code': 0,
    'eos': True,
    'tracked_person_detections': 3,
    'pose_json_saved': True,
    'saved_pose_records': [{'frame_num': 5, 'object_id': 7, 'pose3d': POSE}],
    'broker_pose_records': [{'frame_num': 5, 'object_id': 7, 'pose3d': POSE}],
    'pose_payload_transport': 'file-or-memory-broker',
    'pose_payload_count': 3,
    'overlay_video_saved': True,
    'overlay_skeleton_segments': 20,
    'sampled_frames': [
        {'frame_num': 1, 'object_id': 7, 'pose3d': POSE},
        {'frame_num': 5, 'object_id': 7, 'pose3d': POSE},
        {'frame_num': 9, 'object_id': 7, 'pose3d': POSE},
    ],
}


class ContractTest(unittest.TestCase):
    def test_valid_pose_and_overlay(self):
        self.assertEqual([], evaluate(PINNED, VALID))

    def test_detections_without_pose_or_payload_fail(self):
        for key, value in [('sampled_frames', []), ('pose_json_saved', False),
                           ('pose_payload_count', 0), ('pose_payload_transport', 'log-only')]:
            evidence = copy.deepcopy(VALID)
            evidence[key] = value
            self.assertTrue(evaluate(PINNED, evidence), key)

    def test_saved_and_broker_payload_content_must_match_track(self):
        for key in ('saved_pose_records', 'broker_pose_records'):
            for records in ([], [{'frame_num': 5, 'object_id': 99, 'pose3d': POSE}],
                            [{'frame_num': 5, 'object_id': 7, 'pose3d': POSE[:-4]}],
                            [{'frame_num': 5, 'object_id': 7, 'pose3d': [101.0] + POSE[1:]}],
                            [{'frame_num': 5, 'object_id': 7, 'pose3d': [float('nan')] + POSE[1:]}]):
                evidence = copy.deepcopy(VALID)
                evidence[key] = records
                self.assertTrue(evaluate(PINNED, evidence), (key, records))

    def test_missing_or_nonfinite_keypoint_fails(self):
        for pose in (POSE[:-4], [float('nan')] + POSE[1:]):
            evidence = copy.deepcopy(VALID)
            evidence['sampled_frames'][0]['pose3d'] = pose
            self.assertTrue(evaluate(PINNED, evidence))

    def test_unstable_track_or_missing_overlay_fails(self):
        for key, value in [('object_id', 8), ('overlay_skeleton_segments', 0)]:
            evidence = copy.deepcopy(VALID)
            if key == 'object_id':
                evidence['sampled_frames'][2][key] = value
            else:
                evidence[key] = value
            self.assertTrue(evaluate(PINNED, evidence), key)

    def test_invalid_confidence_or_repeated_frame_fails(self):
        evidence = copy.deepcopy(VALID)
        evidence['sampled_frames'][0]['pose3d'][3] = 1.2
        self.assertTrue(evaluate(PINNED, evidence))
        evidence = copy.deepcopy(VALID)
        evidence['sampled_frames'][1]['frame_num'] = 1
        self.assertTrue(evaluate(PINNED, evidence))

    def test_unpinned_models_or_missing_eos_fail(self):
        self.assertTrue(evaluate(MANIFEST, VALID))
        evidence = copy.deepcopy(VALID)
        evidence['eos'] = False
        self.assertTrue(evaluate(PINNED, evidence))


if __name__ == '__main__':
    unittest.main()
