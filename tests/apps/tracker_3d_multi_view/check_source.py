"""CPU-only drift and syntax checks on open MV3DT sample text inputs."""
import hashlib
import json
from pathlib import Path

root = Path(__file__).resolve().parents[3]
sample = root / 'src/apps/reference_apps/deepstream-tracker-3d-multi-view'
manifest = json.loads((root / 'tests/fixtures/tracker_3d_multi_view/manifest.json').read_text())
for relative, expected in manifest['source_hashes'].items():
    source = sample / relative
    data = source.read_bytes()
    actual = hashlib.sha256(data).hexdigest()
    if actual != expected:
        raise SystemExit(f'{relative}: source hash mismatch: {actual}')
    if source.suffix == '.py':
        compile(data, str(source), 'exec')

script = (sample / 'scripts/test_4cam_ds.sh').read_text()
config = (sample / 'config_templates/config_deepstream.txt').read_text()
tracker = (sample / 'config_templates/config_tracker.yml').read_text()
msgconv = (sample / 'config_templates/config_msgconv.txt').read_text()
pgie = (sample / 'config_templates/config_pgie.txt').read_text()
required = [
    ('four camera source slots', all(f'[source{i}]' in config for i in range(4))),
    ('four camera sensor IDs', all(f'id=Camera{i}' in msgconv for i in range(1, 5))),
    ('Kafka sink', 'msg-broker-conn-str=localhost;9092;mv3dt' in config),
    ('message broker generation', '--enable-msg-broker' in script),
    ('four-camera override', '--config-overrides=override_tracker_4cam.yml' in script),
    ('multi-view associator', 'MultiViewAssociator:' in tracker),
    ('camera calibration paths', all(f'Warehouse_Synthetic_Cam{i:03d}.yml' in tracker for i in range(1, 5))),
    ('PeopleNet Transformer ONNX', 'peoplenet_transformer_model_op17.onnx' in pgie),
]
for name, present in required:
    if not present:
        raise SystemExit(f'{name} missing from unchanged sample')
print('PASS: MV3DT open sample text hashes, syntax, and four-camera Kafka/MV3DT config')
