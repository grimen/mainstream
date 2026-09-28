# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Offline wheel install contract: unmodified `import pyds` has a live shim."""

import importlib.util
import os
import pathlib
import subprocess
import sys
import tarfile
import tempfile
import zipfile

ROOT = pathlib.Path(__file__).parents[2]
BACKEND = ROOT / "packaging/pyds/_pyds_backend.py"


def main():
    spec = importlib.util.spec_from_file_location("_pyds_backend", BACKEND)
    backend = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(backend)
    with tempfile.TemporaryDirectory(prefix="pyds-wheel-") as tmp:
        directory = pathlib.Path(tmp)
        wheel_name = backend.build_wheel(directory)
        sdist_name = backend.build_sdist(directory)
        with tarfile.open(directory / sdist_name) as archive:
            assert any("pyds_lite/_shim/libpyds_shim" in name for name in archive.getnames())
        with zipfile.ZipFile(directory / wheel_name) as wheel:
            names = set(wheel.namelist())
            assert "pyds/__init__.py" in names
            assert "pyds/_suite_meta.py" in names
            assert "pyds_lite/__init__.py" in names
            assert any(n.startswith("pyds_lite/_shim/libpyds_shim") for n in names)
            wheel.extractall(directory / "install")
        code = (
            "import pyds; "
            "b=pyds._test_gst_buffer_with_batch(1); "
            "assert pyds.gst_buffer_get_nvds_batch_meta(b); "
            "assert pyds.NvDsInferTensorMeta and pyds.NvDsAnalyticsFrameMeta; "
            "assert pyds.GstNvDsPreProcessBatchMeta and pyds.CustomDataStruct; "
            "pyds._test_gst_buffer_unref(b)"
        )
        env = os.environ.copy()
        env["PYTHONPATH"] = str(directory / "install")
        subprocess.run([sys.executable, "-c", code], env=env, cwd=tmp, check=True)
    print("pyds wheel import and native shim passed")


if __name__ == "__main__":
    main()
