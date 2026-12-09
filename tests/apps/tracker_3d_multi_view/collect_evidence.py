"""Build MV3DT evidence from the app log and the raw Kafka payloads."""
import json
import re
import sys
from pathlib import Path

from google.protobuf.json_format import MessageToDict
from schema_pb2 import Frame

from hash_assets import dataset_sha256, file_sha256


def main():
    manifest_path, dataset, detector, pose, app_log, payload_dir, exit_code, out_path = sys.argv[1:9]
    manifest = json.loads(Path(manifest_path).read_text())
    eos = {camera: False for camera in manifest["camera_ids"]}
    for line in Path(app_log).read_text(errors="replace").splitlines():
        match = re.search(r"MV3DT_EOS source=(\d+)", line)
        if not match:
            continue
        name = f"Camera{int(match.group(1)) + 1}"
        if name in eos:
            eos[name] = True
    frames = []
    for payload in sorted(Path(payload_dir).glob("msg-*.bin")):
        frame = Frame()
        frame.ParseFromString(payload.read_bytes())
        frames.append(MessageToDict(frame))
    evidence = {
        "sample_path": "unmodified-deepstream-test5-app",
        "dataset_sha256": dataset_sha256(dataset),
        "detector_sha256": file_sha256(detector),
        "pose_model_sha256": file_sha256(pose),
        "app_exit_code": int(exit_code),
        "stream_eos": eos,
        "broker_transport": "kafka-local",
        "broker_topic": "mv3dt",
        "decoded_frames": frames,
    }
    Path(out_path).write_text(json.dumps(evidence))
    print(f"decoded_frames {len(frames)}")


if __name__ == "__main__":
    main()
