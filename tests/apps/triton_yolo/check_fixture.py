"""Reject two-variant config drift and fixture/model-path mismatch."""
import hashlib
import json
from pathlib import Path

root = Path(__file__).resolve().parents[3]
manifest = json.loads((root / 'tests/fixtures/triton_yolo/manifest.json').read_text())
appdir = root / 'src/apps/sample_apps/TritonOnnxYolo'
files = {
    'clip_sha256': root / 'tests/fixtures/triton_yolo/person-car-8f.mp4',
    'app_config_sha256': appdir / 'deepstream_app_triton_config_yolov3.txt',
    'triton_config_sha256': appdir / 'config_triton_inferserver_primary_yolov3_onnx_custom.txt',
    'nvinfer_config_sha256': appdir / 'config_nvinfer.txt',
    'triton_processor_sha256': appdir / 'nvdsinferserver_custom_impl_yolo/nvdsinferserver_custom_process_yolo.cpp',
    'nvinfer_parser_sha256': appdir / 'nvdsinfer_custom_impl_yolo/nvdsinfer_custom_impl_yolo.cpp',
    'triton_model_config_sha256': appdir / 'triton_model_repo/yolov3-10_onnx/config.pbtxt',
}
for key, path in files.items():
    actual = hashlib.sha256(path.read_bytes()).hexdigest()
    if actual != manifest[key]:
        raise SystemExit(f'{path}: hash mismatch {actual}')
app = files['app_config_sha256'].read_text()
triton = files['triton_config_sha256'].read_text()
nvinfer = files['nvinfer_config_sha256'].read_text()
model = files['triton_model_config_sha256'].read_text()
if 'plugin-type=1' not in app or 'config-file=config_triton_inferserver_primary_yolov3_onnx_custom.txt' not in app:
    raise SystemExit('shipped deepstream-app config is not Triton variant')
if 'custom_process_funcion: "CreateInferServerCustomProcess"' not in triton or f'model_name: "{manifest["model_name"]}"' not in triton:
    raise SystemExit('Triton custom processor/model config drift')
if 'parse-bbox-func-name=NvDsInferParseCustomYoloOriginal' not in nvinfer or 'infer-dims=3;320;320' not in nvinfer:
    raise SystemExit('nvinfer custom parser/input shape config drift')
if 'default_model_filename: "yolov3-10.onnx"' not in model:
    raise SystemExit('Triton model file config drift')
print('PASS: Triton YOLO clip hashes and distinct shipped YOLO variant configs')
