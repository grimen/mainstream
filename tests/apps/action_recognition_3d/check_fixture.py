"""Reject input/config drift and mismatched shape/ROI pins."""
import hashlib
import json
import re
from pathlib import Path

root = Path(__file__).resolve().parents[3]
manifest = json.loads((root / 'tests/fixtures/action_recognition_3d/manifest.json').read_text())
appdir = root / 'src/apps/sample_apps/deepstream-3d-action-recognition'
files = {
    'clip_sha256': root / 'tests/fixtures/action_recognition_3d/walk-40f.mp4',
    'app_source_sha256': appdir / 'deepstream_3d_action_recognition.cpp',
    'parser_source_sha256': appdir / 'deepstream_action_config_parse.cpp',
    'app_header_sha256': appdir / 'deepstream_action.h',
    'app_config_sha256': appdir / 'deepstream_action_recognition_config.txt',
    'preprocess_config_sha256': appdir / 'config_preprocess_3d_custom.txt',
    'infer_config_sha256': appdir / 'config_infer_primary_3d_action.txt',
}
for key, path in files.items():
    actual = hashlib.sha256(path.read_bytes()).hexdigest()
    if actual != manifest[key]:
        raise SystemExit(f'{path}: hash mismatch {actual}')
preprocess = files['preprocess_config_sha256'].read_text()
settings = dict(re.findall(r'^([\w-]+)\s*=\s*([^#\n]+)', preprocess, re.M))
shape = [int(x.strip()) for x in settings['network-input-shape'].split(';')]
if shape != manifest['tensor_shape'] or settings['tensor-name'].strip() != manifest['tensor_name']:
    raise SystemExit('preprocess tensor shape/name does not match independent manifest pin')
for source_id, rect in zip(manifest['roi_source_ids'], manifest['roi_rects'], strict=True):
    key = f'roi-params-src-{source_id}'
    if [int(x) for x in settings[key].split(';')] != rect:
        raise SystemExit(f'{key} does not match manifest pin')
app_config = files['app_config_sha256'].read_text()
if 'preprocess-config=config_preprocess_3d_custom.txt' not in app_config or 'infer-config=config_infer_primary_3d_action.txt' not in app_config:
    raise SystemExit('app is not configured for the pinned 3D sequence path')
model_hash = manifest.get('model_sha256')
model_path = root / 'tests/fixtures/action_recognition_3d/action_open.onnx'
if not isinstance(model_hash, str) or len(model_hash) != 64:
    raise SystemExit('model_sha256 is not pinned')
actual_model = hashlib.sha256(model_path.read_bytes()).hexdigest()
if actual_model != model_hash:
    raise SystemExit(f'{model_path}: hash mismatch {actual_model}')
print('PASS: action-recognition fixture/config hashes, 5D shape, and selected ROIs')
