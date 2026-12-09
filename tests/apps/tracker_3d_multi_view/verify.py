"""Independent oracle for decoded local-Kafka MV3DT frames and four EOS events."""
import argparse
import json
import math
from itertools import combinations
from pathlib import Path


def _pinned(value):
    return isinstance(value, str) and len(value) == 64 and all(c in '0123456789abcdef' for c in value)


def evaluate(manifest, evidence):
    errors = []
    for name in ('dataset_sha256', 'detector_sha256', 'pose_model_sha256'):
        if not _pinned(manifest.get(name)):
            errors.append(f'{name} not pinned')
        elif evidence.get(name) != manifest[name]:
            errors.append(f'{name} mismatch')
    if evidence.get('sample_path') != 'unmodified-deepstream-test5-app':
        errors.append('unmodified DeepStream sample path not proven')
    if evidence.get('app_exit_code') != 0:
        errors.append('app did not exit cleanly')
    eos = evidence.get('stream_eos')
    cameras = manifest['camera_ids']
    if not isinstance(eos, dict) or set(eos) != set(cameras) or any(eos[cam] is not True for cam in cameras):
        errors.append('all four camera streams must reach EOS')
    if evidence.get('broker_transport') != 'kafka-local' or evidence.get('broker_topic') != 'mv3dt':
        errors.append('local Kafka mv3dt capture absent')
    frames = evidence.get('decoded_frames')
    if not isinstance(frames, list) or not frames:
        errors.append('no decoded Kafka frame messages')
        return errors
    observations = {}
    for frame in frames:
        if not isinstance(frame, dict):
            errors.append('invalid Kafka frame')
            continue
        frame_id, sensor = frame.get('id'), frame.get('sensorId')
        if not isinstance(frame_id, str) or not frame_id.isdecimal() or sensor not in cameras:
            errors.append('invalid frame or sensor ID')
            continue
        objects = frame.get('objects')
        if not isinstance(objects, list):
            errors.append('invalid Kafka object list')
            continue
        for obj in objects:
            if not isinstance(obj, dict) or not isinstance(obj.get('type'), str) or obj['type'].lower() != 'person':
                continue
            track_id = obj.get('id')
            bbox3d = obj.get('bbox3d')
            coords = bbox3d.get('coordinates') if isinstance(bbox3d, dict) else None
            if not isinstance(track_id, str) or not track_id or not isinstance(coords, list) or len(coords) < 3:
                continue
            if any(not isinstance(v, (int, float)) or isinstance(v, bool) or not math.isfinite(v) for v in coords[:3]):
                continue
            observations.setdefault((frame_id, track_id), []).append((sensor, coords[:3]))
    fused = False
    for group in observations.values():
        for (sensor_a, point_a), (sensor_b, point_b) in combinations(group, 2):
            if (sensor_a != sensor_b and math.dist(point_a[:2], point_b[:2]) <= manifest['world_xy_tolerance']):
                fused = True
                break
        if fused:
            break
    if not fused:
        errors.append('no same-frame person with one global 3D ID across two cameras')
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
    print('PASS: four EOS events and local Kafka fused 3D person track')


if __name__ == '__main__':
    main()
