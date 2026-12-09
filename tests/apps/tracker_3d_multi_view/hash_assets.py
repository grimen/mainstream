"""Shared hashes for the open four-camera set and the two ONNX files."""
import hashlib
from pathlib import Path


def file_sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def dataset_sha256(dataset_dir):
    root = Path(dataset_dir)
    digest = hashlib.sha256()
    files = []
    for sub in ("videos", "camInfo"):
        base = root / sub
        for path in base.rglob("*"):
            if path.is_file():
                files.append(path)
    for path in sorted(files, key=lambda item: item.relative_to(root).as_posix()):
        rel = path.relative_to(root).as_posix()
        digest.update(rel.encode())
        digest.update(b"\0")
        digest.update(path.read_bytes())
    return digest.hexdigest()
