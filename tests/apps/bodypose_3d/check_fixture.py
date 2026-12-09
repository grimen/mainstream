"""Reject fixture drift and pose model/config identity drift."""
import hashlib
import json
from pathlib import Path

root = Path(__file__).resolve().parents[3]
manifest = json.loads((root / 'tests/fixtures/bodypose_3d/manifest.json').read_text())
appdir = root / 'src/apps/reference_apps/deepstream-bodypose-3d'
files = {
    'clip_sha256': root / 'tests/fixtures/bodypose_3d/person-12f.mp4',
    'app_source_sha256': appdir / 'sources/deepstream_pose_estimation_app.cpp',
    'peoplenet_config_sha256': appdir / 'configs/config_infer_primary_peoplenet.txt',
    'bodypose_config_sha256': appdir / 'configs/config_infer_secondary_bodypose3dnet.txt',
    'pose_input_impl_sha256': appdir / 'sources/nvdsinfer_custom_impl_BodyPose3DNet/nvdsinitinputlayers_BodyPose3DNet.cpp',
    'msg_payload_impl_sha256': appdir / 'sources/deepstream-sdk/eventmsg_payload.cpp',
}
for key, path in files.items():
    actual = hashlib.sha256(path.read_bytes()).hexdigest()
    if actual != manifest[key]:
        raise SystemExit(f'{path}: hash mismatch {actual}')
primary = files['peoplenet_config_sha256'].read_text()
secondary = files['bodypose_config_sha256'].read_text()
if 'resnet34_peoplenet_int8.onnx' not in primary:
    raise SystemExit('PeopleNet ONNX config drift')
if 'bodypose3dnet_accuracy.onnx' not in secondary or 'output-blob-names=pose2d;pose2d_org_img;pose25d;pose3d' not in secondary:
    raise SystemExit('BodyPose3DNet ONNX/pose output config drift')
print('PASS: body-pose clip and unchanged pose app/model-config hashes')
