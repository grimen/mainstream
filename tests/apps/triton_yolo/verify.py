"""Independent two-variant detection and box/class agreement oracle."""
import argparse
import json
import math
from pathlib import Path

HASHES = ('clip_sha256', 'app_config_sha256', 'triton_config_sha256',
          'nvinfer_config_sha256', 'triton_processor_sha256',
          'nvinfer_parser_sha256', 'triton_model_config_sha256')
COMPONENTS = {'nvinferserver': 'nvdsinferserver_custom_impl_yolo',
              'nvinfer': 'nvdsinfer_custom_impl_yolo'}


def iou(a, b):
    if (not isinstance(a, list) or not isinstance(b, list) or len(a) != 4 or len(b) != 4
            or any(not isinstance(x, (int, float)) or isinstance(x, bool) or not math.isfinite(x) for x in a + b)
            or a[2] <= 0 or a[3] <= 0 or b[2] <= 0 or b[3] <= 0):
        return 0.0
    left = max(a[0], b[0])
    top = max(a[1], b[1])
    right = min(a[0] + a[2], b[0] + b[2])
    bottom = min(a[1] + a[3], b[1] + b[3])
    overlap = max(0.0, right - left) * max(0.0, bottom - top)
    union = a[2] * a[3] + b[2] * b[3] - overlap
    return overlap / union if union > 0 else 0.0


def evaluate(manifest, evidence):
    errors = []
    for key in HASHES:
        if evidence.get(key) != manifest[key]:
            errors.append(f'{key} mismatch')
    model_hash = manifest.get('model_sha256')
    if not isinstance(model_hash, str) or len(model_hash) != 64:
        errors.append('manifest has no pinned yolov3-10.onnx model hash')
    elif evidence.get('model_sha256') != model_hash:
        errors.append('model_sha256 mismatch')
    if evidence.get('app_binary_kind') != 'real-deepstream-app':
        errors.append('real unmodified deepstream-app build not proven')
    if evidence.get('metadata_probe') != 'per-frame-detection-box-and-class':
        errors.append('direct per-frame detection probe not proven')
    variants = evidence.get('variants')
    if not isinstance(variants, dict) or set(variants) != set(COMPONENTS):
        errors.append('both named variants are required')
        return errors
    selected = {}
    for name, component in COMPONENTS.items():
        variant = variants[name]
        if not isinstance(variant, dict):
            errors.append(f'{name}: invalid evidence')
            continue
        if variant.get('component') != component:
            errors.append(f'{name}: wrong custom component')
        if variant.get('exit_code') != 0 or variant.get('eos') is not True:
            errors.append(f'{name}: no clean EOS')
        detections = variant.get('detections')
        if not isinstance(detections, list):
            errors.append(f'{name}: detections missing')
            continue
        chosen = [d for d in detections if isinstance(d, dict) and d.get('class') in manifest['compared_classes']]
        if len(chosen) < manifest['minimum_detections_per_variant']:
            errors.append(f'{name}: no selected person/car detection')
        for detection in chosen:
            frame = detection.get('frame')
            if not isinstance(frame, int) or isinstance(frame, bool) or not 0 <= frame < manifest['frames']:
                errors.append(f'{name}: invalid frame index')
            if iou(detection.get('box'), detection.get('box')) != 1.0:
                errors.append(f'{name}: invalid xywh box')
        selected[name] = chosen
    if set(selected) == set(COMPONENTS):
        left = selected['nvinferserver']
        right = selected['nvinfer']
        if len(left) != len(right):
            errors.append('selected detection counts differ across variants')
        unmatched = right.copy()
        for detection in left:
            matches = [other for other in unmatched
                       if other.get('frame') == detection.get('frame')
                       and other.get('class') == detection.get('class')
                       and iou(other.get('box'), detection.get('box')) >= manifest['minimum_box_iou']]
            if not matches:
                errors.append('box/class agreement below declared IoU tolerance')
                continue
            best = max(matches, key=lambda other: iou(other['box'], detection['box']))
            unmatched.remove(best)
        if unmatched:
            errors.append('unmatched nvinfer detections')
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
    print('PASS: both variants reached EOS with matching person/car detections')


if __name__ == '__main__':
    main()
