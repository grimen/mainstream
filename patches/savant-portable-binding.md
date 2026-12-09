# Savant portable binding and application conformance

`src/CMakeLists.txt` carries an in-file change notice for #911 and adds the
optional `src/bindings/pysavantboost` subdirectory. The binding compiles the
pinned Savant rotated-box metadata sources unchanged and supplies portable
NvBufSurface mapping and rotated NMS implementations. Rotated-box add/get
overloads unwrap `pyds.get_ptr()` for `pyds_lite` views while retaining the
canonical pointer bindings. It does not link CUDA, NPP, TensorRT, or any
closed-set library. `examples/savant` is the pinned
Mainstream-compatible source fork; application YAML and Python files are not
modified by the acceptance harness.

`src/libs/gst_helper/CMakeLists.txt` carries an in-file change notice and adds
`libnvdsgst_helper.so` from the existing open helper sources for native pyds
consumers. The Savant fork delta is limited to framework compatibility, not
sample edits: `savant/gstreamer/__init__.py` supplies native Gst boxed-type
factories for PyGObject versions that removed argument constructors, and
`savant/gstreamer/pipeline.py` uses the current named pipeline constructor.
The client compatibility package re-exports Savant RS `SinkResult` and wraps
its synchronous and asynchronous sink runners for native messages without the
Python sequence-validator hook. The Kafka/Redis runner explicitly creates its event loop on Python 3.14, and
`MAINSTREAM_ETCD_HOSTS` redirects framework clients to local etcd without
changing sample configurations. The output-converter application uses this
direct path without `proot`; syscall interception of its GPU work intermittently
left KFD event waits with no metadata output. Model input offsets accept one value per actual
channel, including single-channel OCR models. The media-file source duration
probe owns a writable copy of each immutable input buffer and preserves its
timestamps. The FFmpeg source skips empty packets instead of passing null
payloads to GStreamer. The acceptance media
includes the canonical Fisheye, Intersection, and license-plate clips and source
IDs; the Kafka/Redis input loops like the canonical sample. Face ReID's gallery
client accepts `INDEX_IDLE_TIMEOUT` for first-use compilation and finishes after
all gallery replies arrive, including portraits with no detected face, without
changing the indexing algorithm. The LPR benchmark uses a checksummed 60-frame
H.264 derivative with source EOS enabled. The router and metadata-merge services mount the
same IPC directory as their host modules, and transient metadata files are read
with the same partial-write guard as other sinks. Image dimensions are verified
by decoding the produced JPEGs; once the required outputs exist, the harness
closes the sink gracefully and validates all flushed per-source metadata. This
avoids waiting forever for auxiliary custom EOS events held by the host JPEG
encoder/parser. The USB camera uses the
canonical unsynchronized FFmpeg adapter timing. Scene-change acceptance uses the
canonical camera-rotation clip transcoded to H.264 for Savant ingest. The ReID
model requires `[0,1]` input normalization: its published mean/std transform
collapses embeddings, while the corrected input preserves real scene changes.
The 0.1 distance threshold and scene-event oracle are unchanged.
First-use model compilation runs serially, with extended startup windows where
required. The YOLOv11n intersection, custom-output-converter, and traffic-meter
samples disable MIGraphX MLIR to avoid an intermittent KFD wait observed with
its default execution path; their object and counter oracles are unchanged.
Harness children receive a parent-death
signal so an outer SSH timeout cannot leave orphaned compilers.
`src/libs/gstelements/v4l2enc/gstnvv4l2enc.c` adds the lowercase `profile`
alias used by Savant while retaining the legacy `Profile` property.
`libs/gstsavantframemeta/pygstsavantframemeta` accepts the public
`pyds.get_ptr()` pointer for frame metadata so the same wrapper works with
NVIDIA pyds and pyds_lite.
`src/libs/surface/nvbufsurface.c` accepts index 0 on unbatched
(`batchSize == 0`) surfaces, matching the DeepStream frames Savant receives;
`test_map_cuda_contract.c` covers map/unmap on that representation.

`tests/apps/savant_compat/ffmpeg-input-0.2.2.patch` updates the pinned adapter's
Rust dependencies for Python 3.14 and FFmpeg 8 (`ffmpeg-next` 9, PyO3 0.26,
`Stream.parameters()`, and `PyBytes::new_with`). It is applied only to the
separate dependency checkout by `setup_savant.sh`, never to sample applications.

`src/libs/gstelements/nvinfer/nvinfer_cfg.c` accepts complete parenthesized
numeric lists emitted by Savant (`infer-dims`, `offsets`, and color lists).
`nvinfer_engine.c` decodes the public ResNet coverage/bounding-box grid pair
through the same Apache algorithm used by `nvdspostprocess`; this is required
for the unchanged PeopleNet applications. `src/bindings/pyds/schema_shim.c`
and `pyds_lite/_suite_meta.py` expose the frozen tensor unique ID, layer flags,
dimensions, element counts, and device-output pointers used by Savant's NumPy
and CuPy converters. Tensor metadata owns independent host and device copies
when host copying is enabled, including across metadata copies. Provider and
custom-parser outputs retain their actual data types (`FLOAT`, `HALF`, `INT8`,
`INT32`, `INT64`, and `UINT8`) and corresponding byte widths. Built-in detector
decoders convert those typed buffers to floats instead of reinterpreting FP16
bytes as FP32; this preserves RT-DETR scores and ResNet plate coverage values.
Secondary object ROIs are scaled from source-frame coordinates into the mapped
pipeline frame before cropping, and resulting detections are converted back to
source coordinates for the next model. Preprocessing uses the DeepStream
normalization order `(pixel - offset) * scale`, never `pixel * scale - offset`.
OCR crops are inset by 10% on each side to remove plate-border noise without
changing the OCR confidence threshold. LPD, OCRNet, and Adaface use their actual
per-call batch of one on this backend, avoiding padded secondary output buffers;
LPD and OCRNet compile in FP32 because ROCm FP16 produces invalid coverage and
out-of-vocabulary token IDs respectively. Device synchronization failures are
reported instead of exposing unwritten outputs. The fixed OCR crop's token IDs
and probabilities match the CPU reference. `MIGRAPHX_DISABLE_PASSES=simplify_algebra`
avoids a separate compiler crash on the OCR `concat` operator.
`pysavantboost/opencv.py` accepts OpenCV's `M=` affine-matrix keyword used by
Savant's face aligner. The acceptance setup installs rootless Podman and its
helpers in the user account for local RTSP, etcd, Kafka, Redis, router, and
metadata-merge services; it does not require access to the system Docker socket.
Rocksq is built with the standard integer declarations required by its bundled
RocksDB on the host toolchain. The acceptance harness supplies ROCm's compiler
path and rootless container network capabilities without modifying applications.
The setup pins the Python GPU frameworks to ROCm 7.0 and adds build-local HIP/HSA
SONAME aliases so native plugins and Python cannot load two incompatible HIP
runtimes. `pysavantboost` uses CuPy for pointer inspection, allocation, and
copies instead of linking a separate HIP runtime or an unnecessary surface
library. A mixed CuPy/PyTorch allocation test and the unchanged YOLOP sample
cover this interoperability on the RX 7900 XT.

Validation on 2026-11-14: the serial matrix passed 42 of 44 checks, and CTest's
failed-test rerun passed intersection traffic metering and multi-RTSP in
55.89 s and 33.43 s. All 39 supported applications have application-specific
output evidence. AWS Kinesis, the two-camera GigE sample, and TensorRT-only
NanoSAM remain unsupported and are not counted as skipped passes.
