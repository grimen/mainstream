"""Reject fixture drift before any runtime gate."""
import hashlib
import json
from pathlib import Path

root = Path(__file__).resolve().parents[3]
manifest = json.loads((root / 'tests/fixtures/opencv_dsexample/manifest.json').read_text())
for key, relative in (
    ('clip_sha256', 'tests/fixtures/opencv_dsexample/textured-traffic.mp4'),
    ('app_source_sha256', 'src/apps/sample_apps/deepstream-opencv-test/deepstream_opencv_test.c'),
    ('config_sha256', 'src/apps/sample_apps/deepstream-opencv-test/dsopencvtest_pgie_config.txt'),
    ('model_sha256', 'tests/fixtures/opencv_dsexample/detector.onnx'),
):
    actual = hashlib.sha256((root / relative).read_bytes()).hexdigest()
    if actual != manifest[key]:
        raise SystemExit(f'{relative}: hash mismatch {actual}')
print('PASS: OpenCV dsexample fixture and unchanged upstream inputs match manifest')
