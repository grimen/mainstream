"""Independent OpenCV dsexample pixel-evidence oracle; no image golden from the implementation."""
import argparse
import json
import math
from pathlib import Path


def evaluate(manifest, evidence):
    errors = []
    for key in ('app_source_sha256', 'config_sha256', 'clip_sha256'):
        if evidence.get(key) != manifest.get(key):
            errors.append(f'{key} mismatch')
    model_hash = manifest.get('model_sha256')
    if not isinstance(model_hash, str) or len(model_hash) != 64:
        errors.append('manifest has no pinned detector hash')
    elif evidence.get('model_sha256') != model_hash:
        errors.append('model_sha256 mismatch')
    if evidence.get('app_exit_code') != 0 or evidence.get('eos') is not True:
        errors.append('unmodified app did not exit cleanly at EOS')
    if evidence.get('detected_boxes', 0) < manifest['minimum_detected_boxes']:
        errors.append('no model-detected box')
    if evidence.get('frames') != manifest['frames']:
        errors.append('frame count mismatch')
    if evidence.get('opencv_variant') is not True:
        errors.append('dsexample WITH_OPENCV=1 not proven')
    if evidence.get('blur_objects') is not True or evidence.get('full_frame') is not False:
        errors.append('object-only blur configuration not proven')
    if evidence.get('pixel_channel_scale') != manifest['pixel_channel_scale']:
        errors.append('pixel channel scale mismatch; metrics must use raw 0-255 units')
    if evidence.get('pixel_probe') != 'pre-and-post-dsexample-rgba':
        errors.append('missing same-frame pre/post pixel probe')
    for key, bound, comparison in (
        ('inside_variance_ratio', manifest['maximum_inside_variance_ratio'], 'max'),
        ('inside_mean_abs_delta', manifest['minimum_inside_mean_abs_delta'], 'min'),
        ('outside_mean_abs_delta', manifest['maximum_outside_mean_abs_delta'], 'max'),
    ):
        value = evidence.get(key)
        if not isinstance(value, (int, float)) or isinstance(value, bool) or not math.isfinite(value):
            errors.append(f'{key} missing')
        elif comparison == 'max' and not 0 <= value <= bound:
            errors.append(f'{key} above tolerance')
        elif comparison == 'min' and value < bound:
            errors.append(f'{key} below required change')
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
    print('PASS: EOS, model detection, OpenCV variant, inside blur, and outside preservation')


if __name__ == '__main__':
    main()
