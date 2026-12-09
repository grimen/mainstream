# `pyds` compatibility name

Set `PYTHONPATH` to `src/bindings`, build the existing `pyds_shim` target, and
`import pyds` in Python. The import resolves to the **same module object** as
`import pyds_lite`; there is no second binding library or callback registry.

This name covers the `pyds_lite` surface in
[`docs/research/contracts/pyds_lite.pyi`](../../../docs/research/contracts/pyds_lite.pyi):
batch, frame, object, classifier, label, display, and user metadata; GList
traversal; metadata pool/add/remove calls; selected buffer and segmentation
views; and user-meta callbacks. `tests/bindings/test_pyds_import.py` runs the
metadata and display probe shape from the open
[deepstream-test1 sample](https://github.com/NVIDIA-AI-IOT/deepstream_python_apps/blob/master/apps/deepstream-test1/deepstream_test_1.py)
through `import pyds` and checks that a C-side GstBuffer copy retains its writes.
The wider pyds-lite sample suite covers test1, test2, test3 and selected test4
shapes.

The bindings add the public sample-specific metadata views used by the pinned
`deepstream_python_apps` suite: tracker history, analytics, optical flow,
preprocess ROIs, SSD tensor output, and custom user metadata. The SSD parser
source was removed from the DS 9.1 upstream pin, so its parser contract uses
upstream commit `6fdeefb7128435873f7794d2242ed48a1471ad7e` separately.
The `tests/bindings` CTests exercise these views against native C/C++ fixtures
and the unmodified SSD Python parser.

This remains a subset of the complete NVIDIA `pyds` wheel. GPU surface paths
and full app pipelines require the serial AMD hardware validation described by
the app CTests.
