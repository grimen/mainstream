/* SPDX-License-Identifier: Apache-2.0 */
#define _POSIX_C_SOURCE 200809L
/* Standalone component observations of the recorded open engine source. The
 * device mode exercises its real per-sample staging helper; host mode is a CPU
 * metadata contract check and deliberately reports staging as unmeasured. */
#include MAINSTREAM_ENGINE_SOURCE
#include <time.h>

static uint64_t profile_ns(void)
{
    struct timespec value;
    clock_gettime(CLOCK_MONOTONIC, &value);
    return (uint64_t)value.tv_sec * 1000000000 + (uint64_t)value.tv_nsec;
}

static gboolean expected_metadata(NvDsFrameMeta *frame)
{
    unsigned seen = 0;
    for (NvDsObjectMetaList *item = frame->obj_meta_list; item; item = item->next) {
        const NvDsObjectMeta *object = item->data;
        int id = object->class_id;
        if (id < 0 || id >= 20 || (seen & (1u << id)) || !isfinite(object->confidence) ||
            fabsf(object->confidence - 0.9f) > 0.00001f ||
            object->rect_params.left != 25 + (id % 5) * 100 ||
            object->rect_params.top != 25 + (id / 5) * 100 || object->rect_params.width != 30 ||
            object->rect_params.height != 30 || object->rect_params.rotation_angle != 0 ||
            object->detector_bbox_info.org_bbox_coords.width != 30)
            return FALSE;
        seen |= 1u << id;
    }
    return seen == (1u << 20) - 1;
}

int main(int argc, char **argv)
{
    if (argc != 6)
        return 2;
    char *end = NULL;
    unsigned long iterations = strtoul(argv[3], &end, 10);
    if (!iterations || iterations > 100000 || *end)
        return 2;
    gboolean device = strcmp(argv[4], "device") == 0;
    gboolean observed = strcmp(argv[5], "observed") == 0;
    if ((!device && strcmp(argv[4], "host")) || (!observed && strcmp(argv[5], "plain")))
        return 2;
#ifndef MAINSTREAM_HAVE_HIP
    if (device)
        return 2;
#endif
    gst_init(NULL, NULL);
    NvInferEngine *engine = g_new0(NvInferEngine, 1);
    nvinfer_cfg_init(&engine->cfg);
    engine->cfg.num_classes = 80;
    engine->cfg.infer_c = 3;
    engine->cfg.infer_h = engine->cfg.infer_w = 640;
    engine->frame_h = engine->frame_w = 640;
    if (!nvinfer_custom_parser_open(argv[1], argv[2], &engine->custom_lib,
                                    &engine->parse_bbox_func)) {
        nvinfer_cfg_clear(&engine->cfg);
        g_free(engine);
        return 1;
    }
    const size_t elements = 84 * 8400, bytes = elements * sizeof(float);
    float *contents = g_new0(float, elements);
    for (unsigned i = 0; i < 20; ++i) {
        contents[i] = 40 + (i % 5) * 100;
        contents[8400 + i] = 40 + (i / 5) * 100;
        contents[2 * 8400 + i] = contents[3 * 8400 + i] = 30;
        contents[(4 + i) * 8400 + i] = 0.9f;
    }
    int64_t shape[] = {1, 84, 8400};
    ProviderTensor output = {0};
    output.name = "output0";
    output.ptr = contents;
    output.shape = shape;
    output.shape_len = 3;
    output.data_type = NV_PROV_FLOAT;
    output.device = device;
    void *allocation = NULL;
    gboolean valid = TRUE;
#ifdef MAINSTREAM_HAVE_HIP
    if (device) {
        valid = hipMalloc(&allocation, bytes) == hipSuccess;
        if (valid)
            valid = hipMemcpy(allocation, contents, bytes, hipMemcpyHostToDevice) == hipSuccess;
        output.ptr = allocation;
    }
#endif
    uint64_t staging = 0, parsing = 0, attachment = 0, total = 0, detections = 0, calls = 0;
    unsigned long completed = 0;
    for (unsigned long iteration = 0; valid && iteration < iterations + 10; ++iteration) {
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->source_frame_width = frame->source_frame_height = 640;
        nvds_add_frame_meta_to_batch(batch, frame);
        ProviderTensor host = output;
        uint64_t start = profile_ns(), last = start, copy_ns = 0, parse_ns = 0, attach_ns = 0;
#ifdef MAINSTREAM_HAVE_HIP
        if (device)
            valid = stage_primary_outputs(engine, &output, 1, &host);
#endif
        if (observed) {
            uint64_t now = profile_ns();
            copy_ns = device ? now - last : 0;
            last = now;
        }
        NvInferHostLayer layer = {output.name, host.ptr, host.data_type, shape, 3};
        NvDsInferObjectDetectionInfo *objects = NULL;
        int count = 0;
        if (valid)
            valid = nvinfer_custom_parse_bbox(engine->parse_bbox_func, &layer, 1, &engine->cfg, 640,
                                              640, 3, &objects, &count);
        if (observed) {
            uint64_t now = profile_ns();
            parse_ns = now - last;
            last = now;
        }
        valid = valid && count == 20;
        for (int i = 0; valid && i < count; ++i) {
            Det detection = {.cls = (int)objects[i].classId,
                             .conf = objects[i].detectionConfidence,
                             .left = objects[i].left,
                             .top = objects[i].top,
                             .width = objects[i].width,
                             .height = objects[i].height,
                             .rot_rad = objects[i].rotation_angle};
            if (!attach_det(engine, frame, batch, &detection))
                valid = FALSE;
        }
        if (observed)
            attach_ns = profile_ns() - last;
        uint64_t elapsed = profile_ns() - start;
        valid = valid && expected_metadata(frame);
        if (iteration >= 10 && valid) {
            ++completed;
            total += elapsed;
            staging += copy_ns;
            parsing += parse_ns;
            attachment += attach_ns;
            detections += count;
            ++calls;
        }
        g_free(objects);
        nvds_destroy_batch_meta(batch);
    }
#ifdef MAINSTREAM_HAVE_HIP
    gboolean drained = TRUE;
    if (engine->primary_output_stream) {
        drained = hipStreamSynchronize(engine->primary_output_stream) == hipSuccess;
        valid = drained && valid;
        if (drained)
            valid = hipStreamDestroy(engine->primary_output_stream) == hipSuccess && valid;
    }
    /* A failed drain cannot prove that DMA has released either allocation.
     * Leave those buffers to process teardown and report an incomplete run. */
    if (drained && engine->primary_output_host)
        valid = hipHostFree(engine->primary_output_host) == hipSuccess && valid;
    if (drained && allocation)
        valid = hipFree(allocation) == hipSuccess && valid;
#else
    (void)allocation;
#endif
    nvinfer_custom_parser_close(engine->custom_lib);
    nvinfer_cfg_clear(&engine->cfg);
    g_free(engine);
    g_free(contents);
    valid = valid && completed == iterations;
    printf("OUTPUT_PROFILE {\"status\":\"%s\",\"observed\":%s,\"device_staging\":%s,"
           "\"warmup_samples\":10,\"samples\":%lu,\"detections\":%lu,\"parser_calls\":%lu,"
           "\"sample_shape\":[1,84,8400],\"staging_bytes\":%lu,\"staging_ns\":%lu,"
           "\"custom_parse_ns\":%lu,\"attachment_ns\":%lu,\"other_ns\":%lu,\"total_ns\":%lu}\n",
           valid ? "complete" : "failed", observed ? "true" : "false", device ? "true" : "false",
           completed, detections, calls, device ? completed * bytes : 0, staging, parsing,
           attachment, total - staging - parsing - attachment, total);
    return valid ? 0 : 1;
}
