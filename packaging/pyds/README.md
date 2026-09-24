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

For upstream sample verification, clone the Apache-2.0
`NVIDIA-AI-IOT/deepstream_python_apps` repository separately, then run:

```sh
python3 tests/bindings/run_pyds_upstream_samples.py /path/to/deepstream_python_apps
```

The runner uses the upstream Python files without editing them and generates
its own video. `--all` also checks test3 and test4. The current runtime lacks
the tiler's `compute-hw` property, a decoder pad with `memory:NVMM` for test3,
and the broker's `proto-lib` property for test4. The upstream shared
`platform_info.py` imports CUDA bindings even on a CPU machine; the runner
supplies a test-only answer to that platform query.
