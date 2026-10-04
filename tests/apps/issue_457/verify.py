"""Independent temporal-action evidence oracle for the unmodified sample."""
import argparse
import json
from pathlib import Path

HASHES = ('app_source_sha256', 'parser_source_sha256', 'app_header_sha256', 'app_config_sha256', 'preprocess_config_sha256',
          'infer_config_sha256', 'clip_sha256')
REQUIRED_PIPELINE = {'uridecodebin', 'nvstreammux', 'nvdspreprocess', 'nvinfer'}


def evaluate(manifest, evidence):
    errors = []
    for key in HASHES:
        if evidence.get(key) != manifest[key]:
            errors.append(f'{key} mismatch')
    model_hash = manifest.get('model_sha256')
    if not isinstance(model_hash, str) or len(model_hash) != 64:
        errors.append('manifest has no pinned ONNX action-model hash')
    elif evidence.get('model_sha256') != model_hash:
        errors.append('model_sha256 mismatch')
    if evidence.get('app_exit_code') != 0 or evidence.get('eos') is not True:
        errors.append('unmodified app did not exit cleanly at EOS')
    pipeline = evidence.get('pipeline', [])
    if not isinstance(pipeline, list) or not REQUIRED_PIPELINE.issubset(pipeline) or 'nvds3dfilter' in pipeline:
        errors.append('expected sequence-preprocess pipeline; DS3D substitution rejected')
    if evidence.get('preprocess_library') != 'CustomSequenceTensorPreparation':
        errors.append('sequence custom library not proven')
    if evidence.get('app_binary_kind') != 'real-runtime':
        errors.append('real unmodified app build not proven')
    if evidence.get('metadata_probe') != 'preprocess-tensor-and-classifier-per-roi':
        errors.append('missing direct tensor and per-ROI classifier metadata probe')
    if evidence.get('tensor_name') != manifest['tensor_name']:
        errors.append('tensor name mismatch')
    if evidence.get('tensor_shape') != manifest['tensor_shape']:
        errors.append('5D tensor shape mismatch')
    earliest = manifest['sequence_window_frames'] - 1
    tensor_frame = evidence.get('tensor_frame_index')
    if not isinstance(tensor_frame, int) or isinstance(tensor_frame, bool) or tensor_frame < earliest or tensor_frame >= manifest['frames']:
        errors.append('tensor emitted before valid temporal window')
    selected = {str(i) for i in manifest['roi_source_ids']}
    for key in ('observed_frames_by_roi', 'first_label_frame_by_roi', 'labels_by_roi'):
        obj = evidence.get(key)
        if not isinstance(obj, dict) or set(obj) != selected:
            errors.append(f'{key} missing a selected ROI')
            continue
        for roi, value in obj.items():
            if key == 'observed_frames_by_roi':
                if not isinstance(value, int) or isinstance(value, bool) or value < manifest['frames']:
                    errors.append(f'ROI {roi} did not receive the known clip')
            elif key == 'first_label_frame_by_roi':
                if (not isinstance(value, int) or isinstance(value, bool)
                        or value < earliest or value >= manifest['frames']
                        or (isinstance(tensor_frame, int) and value < tensor_frame)):
                    errors.append(f'ROI {roi} label falls outside valid temporal tensor window')
            elif value != manifest['expected_action_label']:
                errors.append(f'ROI {roi} action label mismatch')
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
    print('PASS: 5D tensor after 32-frame window, per-ROI walk labels, and EOS')


if __name__ == '__main__':
    main()
