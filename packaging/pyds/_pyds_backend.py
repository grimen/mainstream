# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""In-tree PEP 517 backend for mainstream's pyds compatibility wheel (#428).

Uses only the stdlib, so `pip install --no-index` works offline with no build
requirements. It packages the existing src/bindings modules as they are and never
changes them. Configuration lives in pyproject.toml ([project] and
[tool.pyds]).

Layouts:
  source tree  packaging/pyds/ + ../../src/bindings
  sdist        <root>/bindings/ next to pyproject.toml
"""

from __future__ import annotations

import base64
import hashlib
import io
import re
import sysconfig
import tarfile
import tomllib
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
_EPOCH = (1980, 1, 1, 0, 0, 0)  # fixed zip timestamps: reproducible wheels
_SHIM_SUFFIXES = (".so", ".dylib", ".dll")
_SHIM_MODES = ("auto", "none", "require")


class BackendError(RuntimeError):
    pass


def _config():
    data = tomllib.loads((HERE / "pyproject.toml").read_text(encoding="utf-8"))
    return data["project"], data["tool"]["pyds"]


def _dist_name(project):
    return re.sub(r"[-_.]+", "_", project["name"]).lower()


def _bindings_root(tool):
    local = HERE / "bindings"  # sdist layout
    root = local if local.is_dir() else (HERE / tool["bindings"]).resolve()
    if not root.is_dir():
        raise BackendError(f"bindings tree not found: {root}")
    return root


def _license_files(tool):
    out = []
    for rel in tool.get("license-files", []):
        local = HERE / Path(rel).name  # sdist layout
        path = local if local.is_file() else (HERE / rel).resolve()
        if not path.is_file():
            raise BackendError(f"license file not found: {rel}")
        out.append(path)
    return out


def _is_source(p):
    return p.suffix == ".py" and "__pycache__" not in p.parts and "_shim" not in p.parts


def _sources(root, tool):
    """(archive path, file) for every Python file the pyds wheel ships."""
    files = []
    for pkg in tool["packages"]:
        if not (root / pkg / "__init__.py").is_file():
            raise BackendError(f"package {pkg} missing in {root}")
        files += [p for p in sorted((root / pkg).rglob("*.py")) if _is_source(p)]
    for ns in tool.get("namespace-packages", []):
        mods = [p for p in sorted((root / ns).rglob("*.py")) if _is_source(p)]
        files += [p for p in mods if p != root / ns / "__init__.py"]
    for mod in tool.get("modules", []):
        path = root / f"{mod}.py"
        if not path.is_file():
            raise BackendError(f"module {mod} missing in {root}")
        files.append(path)
    return [(p.relative_to(root).as_posix(), p) for p in files]


def _shims(root, tool, mode):
    if mode == "none":
        return []
    found = []
    for pkg, stem in tool.get("shims", {}).items():
        shim_dir = root / pkg / "_shim"
        libs = []
        if shim_dir.is_dir():
            libs = [p for p in sorted(shim_dir.iterdir()) if p.stem == stem]
            libs = [p for p in libs if p.suffix in _SHIM_SUFFIXES and p.is_file()]
        if not libs and mode == "require":
            raise BackendError(f"{stem} not built in {shim_dir} (cmake --build build)")
        found += [(p.relative_to(root).as_posix(), p) for p in libs]
    return found


def _shim_mode(config_settings):
    mode = (config_settings or {}).get("shims", "require")
    if mode not in _SHIM_MODES:
        raise BackendError(f"shims={mode!r}: expected one of {', '.join(_SHIM_MODES)}")
    return mode


def _metadata(project):
    lines = [
        "Metadata-Version: 2.1",
        f"Name: {project['name']}",
        f"Version: {project['version']}",
        f"Summary: {project['description']}",
        f"License: {project['license']['text']}",
        f"Requires-Python: {project['requires-python']}",
        "Classifier: License :: OSI Approved :: Apache Software License",
        "Classifier: Programming Language :: Python :: 3",
    ]
    lines += [f"Requires-Dist: {req}" for req in project.get("dependencies", [])]
    return "\n".join(lines) + "\n"


def _platform_tag():
    return re.sub(r"[-.]", "_", sysconfig.get_platform())


def _zip_write(zf, arcname, data, executable=False):
    info = zipfile.ZipInfo(arcname, date_time=_EPOCH)
    info.external_attr = (0o100755 if executable else 0o100644) << 16
    info.compress_type = zipfile.ZIP_DEFLATED
    zf.writestr(info, data)


def _record_row(arcname, data):
    digest = base64.urlsafe_b64encode(hashlib.sha256(data).digest()).rstrip(b"=").decode()
    return f"{arcname},sha256={digest},{len(data)}"


def build_wheel(wheel_directory, config_settings=None, metadata_directory=None):
    project, tool = _config()
    root = _bindings_root(tool)
    shims = _shims(root, tool, _shim_mode(config_settings))
    tag = f"py3-none-{_platform_tag()}" if shims else "py3-none-any"
    name, version = _dist_name(project), project["version"].replace("-", "_")
    dist_info = f"{name}-{version}.dist-info"
    wheel_name = f"{name}-{version}-{tag}.whl"

    entries = [(arc, path.read_bytes(), False) for arc, path in _sources(root, tool)]
    entries += [(arc, path.read_bytes(), True) for arc, path in shims]
    top_level = sorted({arc.split("/")[0].removesuffix(".py") for arc, _, _ in entries})
    wheel_meta = (
        "Wheel-Version: 1.0\n"
        "Generator: mainstream _pyds_backend\n"
        f"Root-Is-Purelib: {'false' if shims else 'true'}\n"
        f"Tag: {tag}\n"
    )
    entries += [(f"{dist_info}/{p.name}", p.read_bytes(), False) for p in _license_files(tool)]
    entries += [
        (f"{dist_info}/METADATA", _metadata(project).encode(), False),
        (f"{dist_info}/WHEEL", wheel_meta.encode(), False),
        (f"{dist_info}/top_level.txt", ("\n".join(top_level) + "\n").encode(), False),
    ]

    out = Path(wheel_directory)
    out.mkdir(parents=True, exist_ok=True)
    record = []
    with zipfile.ZipFile(out / wheel_name, "w") as zf:
        for arc, data, executable in entries:
            _zip_write(zf, arc, data, executable)
            record.append(_record_row(arc, data))
        record.append(f"{dist_info}/RECORD,,")
        _zip_write(zf, f"{dist_info}/RECORD", ("\n".join(record) + "\n").encode())
    return wheel_name


def build_sdist(sdist_directory, config_settings=None):
    project, tool = _config()
    root = _bindings_root(tool)
    base = f"{_dist_name(project)}-{project['version']}"
    files = [
        ("PKG-INFO", _metadata(project).encode()),
        ("pyproject.toml", (HERE / "pyproject.toml").read_bytes()),
        (Path(__file__).name, Path(__file__).read_bytes()),
    ]
    files += [(p.name, p.read_bytes()) for p in _license_files(tool)]
    files += [(f"bindings/{arc}", path.read_bytes()) for arc, path in _sources(root, tool)]
    # This sdist is platform-specific because the binding needs its compiled
    # ctypes shim. Include it so a wheel rebuilt from the archive is usable.
    files += [(f"bindings/{arc}", path.read_bytes())
              for arc, path in _shims(root, tool, "require")]

    out = Path(sdist_directory)
    out.mkdir(parents=True, exist_ok=True)
    name = f"{base}.tar.gz"
    with tarfile.open(out / name, "w:gz", format=tarfile.PAX_FORMAT) as tf:
        for arc, data in files:
            info = tarfile.TarInfo(f"{base}/{arc}")
            info.size, info.mode, info.mtime = len(data), 0o644, 0
            tf.addfile(info, io.BytesIO(data))
    return name
