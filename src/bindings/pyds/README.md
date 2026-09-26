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

This is a subset, not the complete NVIDIA `pyds` wheel. APIs absent from
`pyds_lite` (for example `NvDsInferTensorMeta`, `NvDsEventMsgMeta`, and
`NvDsAnalyticsObjInfo`) remain unavailable under `pyds`. GPU surface APIs
still need the corresponding hardware/backend validation. Applications using
those APIs need separate compatibility work before they can run unchanged.
