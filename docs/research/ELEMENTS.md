# ELEMENTS.md — generated 2026-12-15 by tools/gen-elements.py
# 62 elements registered in fork sources. v1 support set marked per BOUNDARY.md.

| Element | Registered in | Rank | Properties found (heuristic) | v1 status |
|---|---|---|---|---|
| `appsink` | libs/gstelements/appsink/gstmsappsink.c | GST_RANK_PRIMARY | — | see BOUNDARY.md |
| `appsrc` | libs/gstelements/appsink/plugin.c | GST_RANK_PRIMARY | — | see BOUNDARY.md |
| `dsdirection` | apps/reference_apps/anomaly/plugins/gst-dsdirection/gstdsdirection.cpp | GST_RANK_PRIMARY | unique-id | see BOUNDARY.md |
| `dsexample` | gst-plugins/gst-dsexample/gstdsexample.cpp | GST_RANK_PRIMARY | blur-objects, full-frame, processing-height, processing-width, batch-size, gpu-id, unique-id | see BOUNDARY.md |
| `nv3dsink` | libs/gstelements/eglsink/gstnveglglessink.c | GST_RANK_PRIMARY | async, qos, sync, display-id, window-height, window-width, window-x, window-y, gpu-id | see BOUNDARY.md |
| `nvarguscamerasrc` | libs/gstelements/nvarguscamerasrc/gstnvarguscamerasrc.c | GST_RANK_PRIMARY | aelock, awblock, bufapi-version, do-timestamp, maxperf, silent, aeantibanding, ee-mode, tnr-mode, wbmode, ee-strength, exposurecompensation … | see BOUNDARY.md |
| `nvblender` | libs/gstelements/blender/gstnvblender.c | GST_RANK_PRIMARY | nvbuf-memory-type, alpha, gpu-id | see BOUNDARY.md |
| `nvdewarper` | gst-plugins/gst-nvdewarper/gstnvdewarper.cpp | GST_RANK_NONE | silent, config-file, dewarper-lib-version, gpu-id, num-batch-buffers, num-output-buffers, source-id | see BOUNDARY.md |
| `nvds3dbridge` | libs/gstelements/ds3d/gstnvds3dfilter.c | GST_RANK_PRIMARY | config-content, config-file | see BOUNDARY.md |
| `nvds3dfilter` | libs/gstelements/ds3d/gstnvds3dfilter.c | GST_RANK_PRIMARY | config-content, config-file | see BOUNDARY.md |
| `nvds3dmixer` | libs/gstelements/ds3d/gstnvds3dfilter.c | GST_RANK_PRIMARY | config-content, config-file | see BOUNDARY.md |
| `nvdsanalytics` | gst-plugins/gst-nvdsanalytics/gstnvdsanalytics.cpp | GST_RANK_PRIMARY | enable, config-file, unique-id | see BOUNDARY.md |
| `nvdsdynamicsrcbin` | gst-plugins/gst-nvdynamicsrcbin/gstnvdsdynamicsrcbin.c | GST_RANK_PRIMARY | current-id, current-file, gpu-id | see BOUNDARY.md |
| `nvdsframeselector` | libs/gstelements/frameselector/gstnvdsframeselector.c | GST_RANK_PRIMARY | interval | see BOUNDARY.md |
| `nvdslogger` | libs/gstelements/nvdslogger/gstnvdslogger.c | GST_RANK_PRIMARY | show-fps, show-latency, silent, fps-measurement-interval-sec, latency | see BOUNDARY.md |
| `nvdsmetaextract` | gst-plugins/gst-nvdsmetautils/gstnvdsmetaextract.cpp | GST_RANK_NONE | deserialize-lib | see BOUNDARY.md |
| `nvdsmetainsert` | gst-plugins/gst-nvdsmetautils/gstnvdsmetainsert.cpp | GST_RANK_NONE | serialize-lib | see BOUNDARY.md |
| `nvdsmetamux` | gst-plugins/gst-nvdsmetamux/gstnvdsmetamux.cpp | GST_RANK_PRIMARY | active-pad, config-file | see BOUNDARY.md |
| `nvdsmodelmux` | libs/gstelements/modelmux/gstnvdsmodelmux.c | GST_RANK_PRIMARY | — | see BOUNDARY.md |
| `nvdsosd` | gst-plugins/gst-nvdsosd/gstnvdsosd.c | GST_RANK_PRIMARY | display-bbox, display-clock, display-mask, display-text, process-mode, blur-on-gie-class-ids, clock-font, blur-bbox, clock-color, clock-font-size, gpu-id, x-clock-offset … | see BOUNDARY.md |
| `nvdspostprocess` | gst-plugins/gst-nvdspostprocess/gstnvdspostprocess.cpp | GST_RANK_PRIMARY | preprocessor-support, postprocesslib-config-file, postprocesslib-name, gpu-id | see BOUNDARY.md |
| `nvdspreprocess` | gst-plugins/gst-nvdspreprocess/gstnvdspreprocess.cpp | GST_RANK_PRIMARY | enable, process-on-frame, operate-on-gie-id, config-file, target-unique-ids, gpu-id, unique-id | see BOUNDARY.md |
| `nvdsucx` | libs/gstelements/nvdsucx/gstnvdsucx.c | GST_RANK_PRIMARY | buf-type, nvbuf-memory-type, addr, gpu-id, num-conns, num-nvbuf, nvbuf-batch-size, port, raw-buf-size | see BOUNDARY.md |
| `nvdsucxclientsink` | libs/gstelements/nvdsucx/gstnvdsucx.c | GST_RANK_PRIMARY | buf-type, nvbuf-memory-type, addr, gpu-id, num-conns, num-nvbuf, nvbuf-batch-size, port, raw-buf-size | see BOUNDARY.md |
| `nvdsucxclientsrc` | libs/gstelements/nvdsucx/gstnvdsucx.c | GST_RANK_PRIMARY | buf-type, nvbuf-memory-type, addr, gpu-id, num-conns, num-nvbuf, nvbuf-batch-size, port, raw-buf-size | see BOUNDARY.md |
| `nvdsucxserversink` | libs/gstelements/nvdsucx/gstnvdsucx.c | GST_RANK_PRIMARY | buf-type, nvbuf-memory-type, addr, gpu-id, num-conns, num-nvbuf, nvbuf-batch-size, port, raw-buf-size | see BOUNDARY.md |
| `nvdsucxserversrc` | libs/gstelements/nvdsucx/gstnvdsucx.c | GST_RANK_PRIMARY | buf-type, nvbuf-memory-type, addr, gpu-id, num-conns, num-nvbuf, nvbuf-batch-size, port, raw-buf-size | see BOUNDARY.md |
| `nvdsudpsink` | gst-plugins/gst-nvdsudp/gstnvdsudp.c | GST_RANK_PRIMARY | — | see BOUNDARY.md |
| `nvdsudpsrc` | gst-plugins/gst-nvdsudp/gstnvdsudp.c | GST_RANK_PRIMARY | — | see BOUNDARY.md |
| `nvdsvideotemplate` | gst-plugins/gst-nvdsvideotemplate/gstnvdsvideotemplate.cpp | GST_RANK_PRIMARY | dummy-meta-insert, fill-dummy-batch-meta, config-file, customlib-name, customlib-props, props-values, gpu-id | see BOUNDARY.md |
| `nvdsxfer` | libs/gstelements/nvdsxfer/gstnvdsxfer.c | GST_RANK_PRIMARY | nvbuf-memory-type, p2p-gpu-id, batch-size, buffer-pool-size, gpu-id | see BOUNDARY.md |
| `nvdynamicsrcbin` | libs/gstelements/dynamicsrcbin/gstnvdynamicsrcbin.c | GST_RANK_PRIMARY | current-id, current-file, gpu-id | see BOUNDARY.md |
| `nveglglessink` | libs/gstelements/eglsink/gstnveglglessink.c | GST_RANK_PRIMARY | async, qos, sync, display-id, window-height, window-width, window-x, window-y, gpu-id | see BOUNDARY.md |
| `nvimagedec` | gst-plugins/gst-nvimage/gstnvimage.cpp | GST_RANK_PRIMARY+14 | — | see BOUNDARY.md |
| `nvimageenc` | gst-plugins/gst-nvimage/gstnvimage.cpp | GST_RANK_PRIMARY+9 | — | see BOUNDARY.md |
| `nvinfer` | gst-plugins/gst-nvinfer/gstnvinfer.cpp | GST_RANK_PRIMARY | clip-object-outside-roi, crop-objects-to-roi-boundary, input-tensor-meta, output-instance-mask, output-tensor-meta, raw-output-file-write, strongly-typed, process-mode, infer-on-gie-id, raw-output-generated-callback, raw-output-generated-userdata, config-file-path … | see BOUNDARY.md |
| `nvinferaudio` | libs/gstelements/nvinferaudio/gstnvinferaudio.c | GST_RANK_PRIMARY | audio-transform, config-file-path, audio-framesize, audio-hopsize, batch-size, unique-id | see BOUNDARY.md |
| `nvinferserver` | gst-plugins/gst-nvinferserver/gstnvinferserver.cpp | GST_RANK_PRIMARY | input-tensor-meta, infer-on-gie-id, raw-output-generated-callback, raw-output-generated-userdata, config-file-path, infer-on-class-ids, batch-size, interval, process-mode, unique-id | see BOUNDARY.md |
| `nvjpegdec` | libs/gstelements/nvimage/gstnvimage.c | GST_RANK_PRIMARY + 1 | — | see BOUNDARY.md |
| `nvjpegenc` | libs/gstelements/nvimage/gstnvimage.c | GST_RANK_PRIMARY + 1 | — | see BOUNDARY.md |
| `nvmsgbroker` | gst-plugins/gst-nvmsgbroker/gstnvmsgbroker.cpp | GST_RANK_PRIMARY | new-api, config, conn-str, proto-lib, topic, comp-id, sleep-time | see BOUNDARY.md |
| `nvmsgconv` | gst-plugins/gst-nvmsgconv/gstnvmsgconv.cpp | GST_RANK_NONE | dummy-payload, msg2p-newapi, multiple-payloads, payload-type, config, debug-payload-dir, embedding-filter, msg2p-lib, comp-id, frame-interval | see BOUNDARY.md |
| `nvmultistreamtiler` | libs/gstelements/tiler/gstnvmultistreamtiler.c | GST_RANK_PRIMARY | square-seq-grid, nvbuf-memory-type, show-source, custom-tile-config, columns, compute-hw, gpu-id, height, rows, width | see BOUNDARY.md |
| `nvmultiurisrcbin` | gst-plugins/gst-nvmultiurisrcbin/gstdsnvmultiurisrcbin.cpp | GST_RANK_PRIMARY | align-first-buffer, async-process, attach-sys-ts, cache-buffer, disable-audio, disable-passthrough, drop-backward-sei, drop-on-latency, drop-pipeline-eos, enable-error-propagation, enable-padding, extract-sei-sim-time … | see BOUNDARY.md |
| `nvof` | libs/gstelements/nvof/gstnvof.c | GST_RANK_PRIMARY | dump-of-meta, gpu-id, grid-size, pool-size, preset-level | see BOUNDARY.md |
| `nvofvisual` | libs/gstelements/nvof/gstnvofvisual.c | GST_RANK_PRIMARY | gpu-id | see BOUNDARY.md |
| `nvreplay` | gst-plugins/gst-nvreplay/gstnvreplay.cpp | GST_RANK_PRIMARY | file-names, label-dir, max-frame-nums, interval, label-height, label-width | see BOUNDARY.md |
| `nvreplaysrc` | libs/gstelements/nvreplay/gstnvreplaysrc.c | GST_RANK_PRIMARY | file-loop, uri | see BOUNDARY.md |
| `nvsegvisual` | libs/gstelements/segvisual/gstnvsegvisual.c | GST_RANK_PRIMARY | original-background, alpha, batch-size, gpu-id, height, unique-id, width | see BOUNDARY.md |
| `nvstreamdemux` | gst-plugins/gst-nvmultistream2/gstnvmultistream.cpp | GST_RANK_PRIMARY | — | see BOUNDARY.md |
| `nvstreammux` | gst-plugins/gst-nvmultistream2/gstnvmultistream.cpp | GST_RANK_PRIMARY | — | see BOUNDARY.md |
| `nvtracker` | gst-plugins/gst-nvtracker/gstnvtracker.cpp | GST_RANK_PRIMARY | display-tracking-id, input-tensor-meta, sub-batch-err-recovery-trial-cnt, ll-config-file, ll-lib-file, operate-on-class-ids, sub-batches, gpu-id, tensor-meta-gie-id, tracker-height, tracker-width, tracking-id-reset-mode … | see BOUNDARY.md |
| `nvunixfdsink` | libs/gstelements/unixfd/gstnvunixfd.c | GST_RANK_PRIMARY | async, buffer-copy, buffer-timestamp-copy, qos, sync, socket-type, compute-hw, connection-attempts, meta-deserialization-lib, meta-serialization-lib, socket-path, gpu-id | see BOUNDARY.md |
| `nvunixfdsrc` | libs/gstelements/unixfd/gstnvunixfd.c | GST_RANK_PRIMARY | async, buffer-copy, buffer-timestamp-copy, qos, sync, socket-type, compute-hw, connection-attempts, meta-deserialization-lib, meta-serialization-lib, socket-path, gpu-id | see BOUNDARY.md |
| `nvurisrcbin` | gst-plugins/gst-nvurisrcbin/gstdsnvurisrcbin.cpp | GST_RANK_PRIMARY | disable-audio, disable-passthrough, drop-on-latency, extract-sei-type5-data, file-loop, ipc-buffer-timestamp-copy, low-latency-mode, smart-rec-status, buffer-mode, cudadec-memtype, dec-skip-frames, leaky … | see BOUNDARY.md |
| `nvv4l2decoder` | libs/gstelements/v4l2dec/gstnvv4l2dec.c | GST_RANK_PRIMARY + 2 | capture-buffer-dynamic-allocation, capture-io-mode, cudadec-memtype, output-io-mode, skip-frames, drop-frame-interval, gpu-id, num-extra-surfaces, sei-uuid | see BOUNDARY.md |
| `nvv4l2h264enc` | libs/gstelements/v4l2enc/gstnvv4l2enc.c | GST_RANK_PRIMARY | Profile, capture-io-mode, control-rate, output-io-mode, preset-level, profile, tuning-info-id, cq | see BOUNDARY.md |
| `nvv4l2h265enc` | libs/gstelements/v4l2enc/gstnvv4l2enc.c | GST_RANK_PRIMARY | Profile, capture-io-mode, control-rate, output-io-mode, preset-level, profile, tuning-info-id, cq | see BOUNDARY.md |
| `nvv4l2h26xenc` | libs/gstelements/v4l2enc/gstnvv4l2enc.c | GST_RANK_PRIMARY | Profile, capture-io-mode, control-rate, output-io-mode, preset-level, profile, tuning-info-id, cq | see BOUNDARY.md |
| `nvvideoconvert` | libs/gstelements/videoconvert/gstnvvideoconvert.c | GST_RANK_PRIMARY | allow-odd-crop, bl-output, contiguous-buffers, disable-passthrough, compute-hw, copy-hw, flip-method, interpolation-method, nvbuf-memory-type, dest-crop, src-crop, gpu-id … | see BOUNDARY.md |
| `nvvideoencfilesinkbin` | libs/gstelements/nvvideoencfilesinkbin/gstnvvideoencfilesinkbin.c | GST_RANK_NONE | output-file, bitrate, codec, container, enc-type, gpu-id | see BOUNDARY.md |
| `nvvideotestsrc` | gst-plugins/gst-nvvideotestsrc/gstnvvideotestsrc.cpp | GST_RANK_PRIMARY | file-loop, is-live, animation-mode, memtype, pattern, horizontal-speed, fixed-jitter, location, gpu-id, max-jitter | see BOUNDARY.md |
