"""Fail-closed AMD gate; a real four-camera/Kafka collector is not wired yet."""
import json
import os
import sys
from pathlib import Path

manifest = json.loads((Path(__file__).parents[2] / 'fixtures/issue_468/manifest.json').read_text())
if os.environ.get('ISSUE468_ENABLE_AMD') != '1':
    print('SKIP: #468 AMD four-camera MV3DT acceptance requires ISSUE468_ENABLE_AMD=1')
    sys.exit(0)
if any(not manifest.get(key) for key in ('dataset_sha256', 'detector_sha256', 'pose_model_sha256')):
    print('BLOCKED: #468 dataset and ONNX model hashes are unpinned; no app launched', file=sys.stderr)
    sys.exit(1)
print('BLOCKED: #468 real DeepStream/Kafka/EOS collector is not wired; no app launched', file=sys.stderr)
sys.exit(1)
