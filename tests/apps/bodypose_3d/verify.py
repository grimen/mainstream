"""Independent body-pose, stable-track, overlay, JSON, and EOS oracle."""
import argparse
import json
import math
from pathlib import Path

HASHES = ('clip_sha256', 'app_source_sha256', 'peoplenet_config_sha256',
          'bodypose_config_sha256', 'pose_input_impl_sha256', 'msg_payload_impl_sha256')


def valid_pose(pose, manifest):
    if (not isinstance(pose, list)
            or len(pose) != manifest['keypoints_per_person'] * manifest['floats_per_keypoint']):
        return False
    for index, value in enumerate(pose):
        if not isinstance(value, (int, float)) or isinstance(value, bool) or not math.isfinite(value):
            return False
        if index % 4 == 3 and not manifest['confidence_range'][0] <= value <= manifest['confidence_range'][1]:
            return False
    return True


def evaluate(manifest, evidence):
    errors = []
    for key in HASHES:
        if evidence.get(key) != manifest[key]:
            errors.append(f'{key} mismatch')
    for key in ('peoplenet_sha256', 'bodypose3dnet_sha256'):
        pinned = manifest.get(key)
        if not isinstance(pinned, str) or len(pinned) != 64:
            errors.append(f'{key} unpinned')
        elif evidence.get(key) != pinned:
            errors.append(f'{key} mismatch')
    if evidence.get('app_binary_kind') != 'real-unmodified-bodypose-app':
        errors.append('real unmodified app build not proven')
    if evidence.get('app_exit_code') != 0 or evidence.get('eos') is not True:
        errors.append('app did not exit cleanly at EOS')
    detections = evidence.get('tracked_person_detections')
    if not isinstance(detections, int) or isinstance(detections, bool) or detections < 1:
        errors.append('no tracked person detection')
    if evidence.get('pose_json_saved') is not True:
        errors.append('pose JSON payload absent')
    payload_count = evidence.get('pose_payload_count')
    if (evidence.get('pose_payload_transport') != manifest['pose_payload_transport']
            or not isinstance(payload_count, int) or isinstance(payload_count, bool)
            or payload_count < manifest['minimum_pose_payloads']):
        errors.append('file/memory broker pose payload absent')
    if evidence.get('overlay_video_saved') is not True:
        errors.append('overlay output video absent')
    segments = evidence.get('overlay_skeleton_segments')
    if (not isinstance(segments, int) or isinstance(segments, bool)
            or segments < manifest['minimum_overlay_skeleton_segments']):
        errors.append('skeleton overlay not proven')
    frames = evidence.get('sampled_frames')
    if not isinstance(frames, list) or len(frames) < manifest['minimum_sampled_track_frames']:
        errors.append('insufficient sampled track frames')
        return errors
    frame_numbers = set()
    track_ids = set()
    for frame in frames:
        if not isinstance(frame, dict):
            errors.append('invalid frame record')
            continue
        number = frame.get('frame_num')
        track = frame.get('object_id')
        if not isinstance(number, int) or isinstance(number, bool) or not 0 <= number < manifest['frames']:
            errors.append('invalid frame number')
        else:
            frame_numbers.add(number)
        if not isinstance(track, int) or isinstance(track, bool) or track < 0:
            errors.append('invalid tracking ID')
        else:
            track_ids.add(track)
        pose = frame.get('pose3d')
        if not isinstance(pose, list) or len(pose) != manifest['keypoints_per_person'] * manifest['floats_per_keypoint']:
            errors.append('pose3d does not contain 34x4 values')
            continue
        for index, value in enumerate(pose):
            if not isinstance(value, (int, float)) or isinstance(value, bool) or not math.isfinite(value):
                errors.append('nonfinite or nonnumeric pose3d value')
                break
            if index % 4 == 3 and not manifest['confidence_range'][0] <= value <= manifest['confidence_range'][1]:
                errors.append('keypoint confidence outside declared range')
                break
    for field in ('saved_pose_records', 'broker_pose_records'):
        records = evidence.get(field)
        if not isinstance(records, list) or not records:
            errors.append(f'{field} has no parsed pose payload')
            continue
        matched = False
        for record in records:
            if not isinstance(record, dict) or not valid_pose(record.get('pose3d'), manifest):
                continue
            for frame in frames:
                if (isinstance(frame, dict) and record.get('frame_num') == frame.get('frame_num')
                        and record.get('object_id') == frame.get('object_id')
                        and valid_pose(frame.get('pose3d'), manifest)
                        and all(abs(a - b) <= manifest['payload_pose_tolerance']
                                for a, b in zip(record['pose3d'], frame['pose3d']))):
                    matched = True
                    break
            if matched:
                break
        if not matched:
            errors.append(f'{field} has no pose matching the sampled tracked person')
    if len(frame_numbers) < manifest['minimum_sampled_track_frames']:
        errors.append('sampled frame numbers are not distinct')
    if len(track_ids) != 1:
        errors.append('tracking ID changed across sampled sequence')
    return errors


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('manifest', type=Path)
    parser.add_argument('evidence', type=Path)
    args = parser.parse_args()
    errors = evaluate(json.loads(args.manifest.read_text()), json.loads(args.evidence.read_text()))
    if errors:
        print('\n'.join(errors))
        raise SystemExit(1)
    print('PASS: stable tracked person, 34 finite 3D points, overlay, pose JSON, EOS')


if __name__ == '__main__':
    main()
