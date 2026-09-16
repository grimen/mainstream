# ELEMENTS.md — generated 2026-09-17 by tools/gen-elements.py
# 27 elements registered in fork sources. v1 support set marked per BOUNDARY.md.

| Element | Registered in | Rank | Properties found (heuristic) | v1 status |
|---|---|---|---|---|
| `dsdirection` | apps/reference_apps/anomaly/plugins/gst-dsdirection/gstdsdirection.cpp | GST_RANK_PRIMARY | unique-id | see BOUNDARY.md |
| `dsexample` | gst-plugins/gst-dsexample/gstdsexample.cpp | GST_RANK_PRIMARY | blur-objects, full-frame, processing-height, processing-width, batch-size, gpu-id, unique-id | see BOUNDARY.md |
| `nvdewarper` | gst-plugins/gst-nvdewarper/gstnvdewarper.cpp | GST_RANK_NONE | silent, config-file, dewarper-lib-version, gpu-id, num-batch-buffers, num-output-buffers, source-id | see BOUNDARY.md |
| `nvdsanalytics` | gst-plugins/gst-nvdsanalytics/gstnvdsanalytics.cpp | GST_RANK_PRIMARY | enable, config-file, unique-id | see BOUNDARY.md |
| `nvdsdynamicsrcbin` | gst-plugins/gst-nvdynamicsrcbin/gstnvdsdynamicsrcbin.c | GST_RANK_PRIMARY | current-id, current-file, gpu-id | see BOUNDARY.md |
| `nvdsmetaextract` | gst-plugins/gst-nvdsmetautils/gstnvdsmetaextract.cpp | GST_RANK_NONE | deserialize-lib | see BOUNDARY.md |
| `nvdsmetainsert` | gst-plugins/gst-nvdsmetautils/gstnvdsmetainsert.cpp | GST_RANK_NONE | serialize-lib | see BOUNDARY.md |
| `nvdsmetamux` | gst-plugins/gst-nvdsmetamux/gstnvdsmetamux.cpp | GST_RANK_PRIMARY | active-pad, config-file | see BOUNDARY.md |
| `nvdsosd` | gst-plugins/gst-nvdsosd/gstnvdsosd.c | GST_RANK_PRIMARY | display-bbox, display-clock, display-mask, display-text, process-mode, blur-on-gie-class-ids, clock-font, blur-bbox, clock-color, clock-font-size, gpu-id, x-clock-offset … | see BOUNDARY.md |
| `nvdspostprocess` | gst-plugins/gst-nvdspostprocess/gstnvdspostprocess.cpp | GST_RANK_PRIMARY | preprocessor-support, postprocesslib-config-file, postprocesslib-name, gpu-id | see BOUNDARY.md |
| `nvdspreprocess` | gst-plugins/gst-nvdspreprocess/gstnvdspreprocess.cpp | GST_RANK_PRIMARY | enable, process-on-frame, operate-on-gie-id, config-file, target-unique-ids, gpu-id, unique-id | see BOUNDARY.md |
| `nvdsudpsink` | gst-plugins/gst-nvdsudp/gstnvdsudp.c | GST_RANK_PRIMARY | — | see BOUNDARY.md |
| `nvdsudpsrc` | gst-plugins/gst-nvdsudp/gstnvdsudp.c | GST_RANK_PRIMARY | — | see BOUNDARY.md |
| `nvdsvideotemplate` | gst-plugins/gst-nvdsvideotemplate/gstnvdsvideotemplate.cpp | GST_RANK_PRIMARY | dummy-meta-insert, fill-dummy-batch-meta, config-file, customlib-name, customlib-props, props-values, gpu-id | see BOUNDARY.md |
| `nvimagedec` | gst-plugins/gst-nvimage/gstnvimage.cpp | GST_RANK_PRIMARY+14 | — | see BOUNDARY.md |
| `nvimageenc` | gst-plugins/gst-nvimage/gstnvimage.cpp | GST_RANK_PRIMARY+9 | — | see BOUNDARY.md |
| `nvinfer` | gst-plugins/gst-nvinfer/gstnvinfer.cpp | GST_RANK_PRIMARY | clip-object-outside-roi, crop-objects-to-roi-boundary, input-tensor-meta, output-instance-mask, output-tensor-meta, raw-output-file-write, strongly-typed, process-mode, infer-on-gie-id, raw-output-generated-callback, raw-output-generated-userdata, config-file-path … | see BOUNDARY.md |
| `nvinferserver` | gst-plugins/gst-nvinferserver/gstnvinferserver.cpp | GST_RANK_PRIMARY | input-tensor-meta, infer-on-gie-id, raw-output-generated-callback, raw-output-generated-userdata, config-file-path, infer-on-class-ids, batch-size, interval, process-mode, unique-id | see BOUNDARY.md |
| `nvmsgbroker` | gst-plugins/gst-nvmsgbroker/gstnvmsgbroker.cpp | GST_RANK_PRIMARY | new-api, config, conn-str, proto-lib, topic, comp-id, sleep-time | see BOUNDARY.md |
| `nvmsgconv` | gst-plugins/gst-nvmsgconv/gstnvmsgconv.cpp | GST_RANK_NONE | dummy-payload, msg2p-newapi, multiple-payloads, payload-type, config, debug-payload-dir, embedding-filter, msg2p-lib, comp-id, frame-interval | see BOUNDARY.md |
| `nvmultiurisrcbin` | gst-plugins/gst-nvmultiurisrcbin/gstdsnvmultiurisrcbin.cpp | GST_RANK_PRIMARY | align-first-buffer, async-process, attach-sys-ts, cache-buffer, disable-audio, disable-passthrough, drop-backward-sei, drop-on-latency, drop-pipeline-eos, enable-error-propagation, enable-padding, extract-sei-sim-time … | see BOUNDARY.md |
| `nvreplay` | gst-plugins/gst-nvreplay/gstnvreplay.cpp | GST_RANK_PRIMARY | file-names, label-dir, max-frame-nums, interval, label-height, label-width | see BOUNDARY.md |
| `nvstreamdemux` | gst-plugins/gst-nvmultistream2/gstnvmultistream.cpp | GST_RANK_PRIMARY | — | see BOUNDARY.md |
| `nvstreammux` | gst-plugins/gst-nvmultistream2/gstnvmultistream.cpp | GST_RANK_PRIMARY | — | see BOUNDARY.md |
| `nvtracker` | gst-plugins/gst-nvtracker/gstnvtracker.cpp | GST_RANK_PRIMARY | display-tracking-id, input-tensor-meta, sub-batch-err-recovery-trial-cnt, ll-config-file, ll-lib-file, operate-on-class-ids, sub-batches, gpu-id, tensor-meta-gie-id, tracker-height, tracker-width, tracking-id-reset-mode … | see BOUNDARY.md |
| `nvurisrcbin` | gst-plugins/gst-nvurisrcbin/gstdsnvurisrcbin.cpp | GST_RANK_PRIMARY | disable-audio, disable-passthrough, drop-on-latency, extract-sei-type5-data, file-loop, ipc-buffer-timestamp-copy, low-latency-mode, smart-rec-status, buffer-mode, cudadec-memtype, dec-skip-frames, leaky … | see BOUNDARY.md |
| `nvvideotestsrc` | gst-plugins/gst-nvvideotestsrc/gstnvvideotestsrc.cpp | GST_RANK_PRIMARY | file-loop, is-live, animation-mode, memtype, pattern, horizontal-speed, fixed-jitter, location, gpu-id, max-jitter | see BOUNDARY.md |
