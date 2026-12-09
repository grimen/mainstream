# Mainstream `pyds` compatibility package

Build mainstream and install the local wheel from this checkout:

```sh
cmake -B build -S src
cmake --build build --target pyds_shim
python3 -m pip install --no-deps --no-build-isolation packaging/pyds
python3 -c 'import pyds; print(pyds.NvDsFrameMeta)'
```

The wheel contains `pyds`, the shared `pyds_lite` implementation, and its
native shim. It is built offline without NVIDIA CUDA or TensorRT packages.
The PEP 517 backend requires the shim to be built first, so a wheel that would
import but fail on its first metadata call is rejected.

For upstream sample verification, initialize the pinned Apache-2.0 submodule,
then run:

```sh
git submodule update --init examples/nvidia/deepstream_python_apps
python3 tests/bindings/run_pyds_upstream_samples.py examples/nvidia/deepstream_python_apps
```

The runner uses the upstream Python files without editing them and generates
its own video. `--all` checks test1 through test4; `--sample N` runs one app
for CTest. `DEEPSTREAM_PYTHON_APPS` can select another checkout of the same
pinned commit. The upstream shared `platform_info.py` imports CUDA bindings
even on a CPU machine; this CPU runner supplies a test-only answer to that
platform query. The hardware conformance launchers in `tests/apps/python_samples`,
`python_remainder`, and `cupy_multistream` do not use that hook.
