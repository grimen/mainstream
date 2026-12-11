# Object JPEG encoder

`libnvds_batch_jpegenc` implements the four symbols in the public
`includes/nvds_obj_encode.h` header without loading NVIDIA's closed binary.
`nvds_obj_enc_process` snapshots and transforms the selected crop before
returning, then queues JPEG compression and file output on a context worker.
`nvds_obj_enc_finish` waits for queued work. The source surface and frame/object
metadata can be released after `process` returns. Attached JPEG metadata is
ready for reading or copying after `finish`; the worker retains its output
state if the batch metadata is released earlier. Setting `calcEncodeTime`
prints the JPEG compression duration in milliseconds to stderr.

The encoder stages the selected batch surface into system memory, uses
`NvBufSurfTransform` for crop, scale, and RGB conversion, then selects the
GStreamer VA-API JPEG encoder (`vajpegenc`) when the driver exposes it and
falls back to libjpeg-turbo. It supports the transform's RGB/BGR/RGBA/BGRA/GRAY8/NV12
input formats, with JPEG bytes attached as `NVDS_CROP_IMAGE_META` using deep
copy and release callbacks. File output supports caller filenames and the
public header's generated naming convention.

`obj_encode_gpu` verifies a HIP write through a VA-backed DMABUF, its export
and import, frame/object JPEG decode, and attached metadata on the RX 7900 XT.
That GPU exposes VA JPEG decode but not encode, so JPEG compression there uses
libjpeg-turbo. Without a visible HIP device the test skips (exit 77) unless
`MAINSTREAM_REQUIRE_AMD` is set. `obj_encode_faults` fails one call at a time
in a private build of the encoder, chosen by kind and by the encoder function
that makes it, and checks the documented result and cleanup. The VA JPEG path
runs only where GStreamer exposes `vajpegenc`, so CPU and coverage hosts
without it leave `encode_va_jpeg` unmeasured. `obj_encode_sample` runs the unchanged sample source on a
generated clip and checks the metadata JPEGs read by its OSD probe. Its test
build adapter maps the portable mux's attached `NvBufSurface` metadata into
the upstream probe's `gst_buffer_map` convention; the sample's source is not
edited. The generated clip uses the supported CPU NVMM decoder alias before
the mux creates its VA/HIP output surface.
