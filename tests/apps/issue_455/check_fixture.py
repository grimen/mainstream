"""Reject fixture drift before any runtime gate."""
import hashlib
import json
from pathlib import Path

root = Path(__file__).resolve().parents[3]
manifest = json.loads((root / 'tests/fixtures/issue_455/manifest.json').read_text())
for key, relative in (
    ('clip_sha256', 'tests/fixtures/issue_455/textured-traffic.mp4'),
    ('app_source_sha256', 'src/apps/sample_apps/deepstream-opencv-test/deepstream_opencv_test.c'),
    ('config_sha256', 'src/apps/sample_apps/deepstream-opencv-test/dsopencvtest_pgie_config.txt'),
    ('model_sha256', 'tests/fixtures/issue_455/detector.onnx'),
):
    actual = hashlib.sha256((root / relative).read_bytes()).hexdigest()
    if actual != manifest[key]:
        raise SystemExit(f'{relative}: hash mismatch {actual}')
print('PASS: #455 fixture and unchanged upstream inputs match manifest')
