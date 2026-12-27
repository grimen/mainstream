/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Clean-room implementation based on the public nvds_obj_encode.h contract. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <pthread.h>
#include <ctype.h>
#include <setjmp.h>
#include <time.h>
#include <jpeglib.h>
#include <limits.h>
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include "nvbufsurface.h"
#include "nvbufsurftransform.h"
#include "nvdsmeta.h"
#include "nvds_obj_encode.h"

typedef struct _OutputState {
    NvDsObjEncOutParams params; /* public metadata pointer points to this field */
    pthread_mutex_t mutex;
    size_t refs;
} OutputState;

typedef struct _EncodeJob {
    NvBufSurface *rgb;
    OutputState *output;
    int quality;
    bool save_img;
    bool calc_encode_time;
    char filename[FILE_NAME_SIZE];
    struct _EncodeJob *next;
} EncodeJob;

struct _NvDsObjEncCtx {
    int gpu_id;
    pthread_mutex_t mutex;
    pthread_cond_t drained;
    pthread_t worker;
    EncodeJob *head;
    EncodeJob *tail;
    size_t pending;
    bool stopping;
};

static OutputState *output_new(void)
{
    OutputState *state = calloc(1, sizeof(*state));
    if (!state)
        return NULL;
    if (pthread_mutex_init(&state->mutex, NULL) != 0) {
        free(state);
        return NULL;
    }
    state->refs = 1;
    return state;
}

static void output_ref(OutputState *state)
{
    pthread_mutex_lock(&state->mutex);
    state->refs++;
    pthread_mutex_unlock(&state->mutex);
}

static void output_unref(OutputState *state)
{
    if (!state)
        return;
    pthread_mutex_lock(&state->mutex);
    bool last = --state->refs == 0;
    pthread_mutex_unlock(&state->mutex);
    if (last) {
        pthread_mutex_destroy(&state->mutex);
        free(state->params.outBuffer);
        free(state);
    }
}

static gpointer copy_output(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *meta = data;
    if (!meta || !meta->user_meta_data)
        return NULL;
    OutputState *src = meta->user_meta_data;
    OutputState *dst = output_new();
    if (!dst)
        return NULL;
    pthread_mutex_lock(&src->mutex);
    /* Metadata is ready for reading and copying after nvds_obj_enc_finish. */
    if (src->params.outBuffer && src->params.outLen <= SIZE_MAX) {
        dst->params.outBuffer = malloc((size_t)src->params.outLen);
        if (dst->params.outBuffer) {
            memcpy(dst->params.outBuffer, src->params.outBuffer, (size_t)src->params.outLen);
            dst->params.outLen = src->params.outLen;
        }
    }
    pthread_mutex_unlock(&src->mutex);
    if (!dst->params.outBuffer) {
        output_unref(dst);
        return NULL;
    }
    return &dst->params;
}

static void release_output(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *meta = data;
    if (!meta || !meta->user_meta_data)
        return;
    output_unref(meta->user_meta_data);
    meta->user_meta_data = NULL;
}

struct jpeg_error_jump {
    struct jpeg_error_mgr pub;
    jmp_buf jump;
};
static void jpeg_failed(j_common_ptr c)
{
    struct jpeg_error_jump *err = (struct jpeg_error_jump *)c->err;
    longjmp(err->jump, 1);
}

static NvDsObjEncOutParams *encode_rgb(NvBufSurfaceParams *image, int quality)
{
    struct jpeg_compress_struct c = {0};
    struct jpeg_error_jump error;
    unsigned char *buffer = NULL;
    unsigned long length = 0;
    c.err = jpeg_std_error(&error.pub);
    error.pub.error_exit = jpeg_failed;
    if (setjmp(error.jump)) {
        jpeg_destroy_compress(&c);
        free(buffer);
        return NULL;
    }
    jpeg_create_compress(&c);
    jpeg_mem_dest(&c, &buffer, &length);
    c.image_width = image->width;
    c.image_height = image->height;
    c.input_components = 3;
    c.in_color_space = JCS_RGB;
    jpeg_set_defaults(&c);
    jpeg_set_quality(&c, quality ? quality : 80, TRUE);
    jpeg_start_compress(&c, TRUE);
    uint8_t *pixels = image->mappedAddr.addr[0];
    unsigned stride = image->planeParams.pitch[0];
    while (c.next_scanline < c.image_height) {
        JSAMPROW row = pixels + (size_t)c.next_scanline * stride;
        jpeg_write_scanlines(&c, &row, 1);
    }
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    NvDsObjEncOutParams *out = calloc(1, sizeof(*out));
    if (!out) {
        free(buffer);
        return NULL;
    }
    out->outBuffer = buffer;
    out->outLen = length;
    return out;
}

/* The GStreamer VA encoder uses VA-API's JPEG encode entrypoint when its
 * driver exposes one. The RGB crop is already owned by this worker; stage it
 * as a packed GstBuffer and use libjpeg if VA JPEG is unavailable or fails. */
static NvDsObjEncOutParams *encode_va_jpeg(NvBufSurfaceParams *image, int quality)
{
    if (!gst_is_initialized()) {
        GError *error = NULL;
        gboolean ok = gst_init_check(NULL, NULL, &error);
        if (error)
            g_error_free(error);
        if (!ok)
            return NULL;
    }
    GstElementFactory *factory = gst_element_factory_find("vajpegenc");
    if (!factory)
        return NULL;
    gst_object_unref(factory);

    GError *error = NULL;
    GstElement *pipeline =
        gst_parse_launch("appsrc name=source is-live=false format=bytes ! videoconvert ! "
                         "video/x-raw,format=NV12 ! vajpegenc name=encoder ! "
                         "appsink name=sink sync=false",
                         &error);
    if (error)
        g_error_free(error);
    if (!pipeline)
        return NULL;
    NvDsObjEncOutParams *out = NULL;
    GstElement *source = gst_bin_get_by_name(GST_BIN(pipeline), "source");
    GstElement *encoder = gst_bin_get_by_name(GST_BIN(pipeline), "encoder");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipeline), "sink");
    if (!source || !encoder || !sink)
        goto done;
    if (!image->width || !image->height || image->width > INT_MAX / 3 || image->height > INT_MAX)
        goto done;
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(encoder), "quality"))
        g_object_set(encoder, "quality", quality ? quality : 80, NULL);
    GstCaps *caps = gst_caps_new_simple(
        "video/x-raw", "format", G_TYPE_STRING, "RGB", "width", G_TYPE_INT, (int)image->width,
        "height", G_TYPE_INT, (int)image->height, "framerate", GST_TYPE_FRACTION, 1, 1, NULL);
    gst_app_src_set_caps(GST_APP_SRC(source), caps);
    gst_caps_unref(caps);
    size_t row_bytes = (size_t)image->width * 3;
    if (!image->mappedAddr.addr[0] || row_bytes > image->planeParams.pitch[0] ||
        image->height > SIZE_MAX / row_bytes)
        goto done;
    size_t bytes = row_bytes * image->height;
    GstBuffer *input = gst_buffer_new_allocate(NULL, bytes, NULL);
    if (!input)
        goto done;
    GstMapInfo map = GST_MAP_INFO_INIT;
    if (!gst_buffer_map(input, &map, GST_MAP_WRITE)) {
        gst_buffer_unref(input);
        goto done;
    }
    for (uint32_t y = 0; y < image->height; y++)
        memcpy(map.data + (size_t)y * row_bytes,
               (uint8_t *)image->mappedAddr.addr[0] + (size_t)y * image->planeParams.pitch[0],
               row_bytes);
    gst_buffer_unmap(input, &map);
    GST_BUFFER_PTS(input) = 0;
    GST_BUFFER_DURATION(input) = GST_SECOND;
    if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        gst_buffer_unref(input);
        goto done;
    }
    if (gst_app_src_push_buffer(GST_APP_SRC(source), input) != GST_FLOW_OK)
        goto done;
    (void)gst_app_src_end_of_stream(GST_APP_SRC(source));
    GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 5 * GST_SECOND);
    if (sample) {
        GstBuffer *encoded = gst_sample_get_buffer(sample);
        size_t length = encoded ? gst_buffer_get_size(encoded) : 0;
        if (length > 4) {
            out = calloc(1, sizeof(*out));
            if (out) {
                out->outBuffer = malloc(length);
                if (out->outBuffer &&
                    gst_buffer_extract(encoded, 0, out->outBuffer, length) == length &&
                    out->outBuffer[0] == 0xff && out->outBuffer[1] == 0xd8 &&
                    out->outBuffer[length - 2] == 0xff && out->outBuffer[length - 1] == 0xd9)
                    out->outLen = length;
                else {
                    free(out->outBuffer);
                    free(out);
                    out = NULL;
                }
            }
        }
        gst_sample_unref(sample);
    }
done:
    gst_element_set_state(pipeline, GST_STATE_NULL);
    if (source)
        gst_object_unref(source);
    if (encoder)
        gst_object_unref(encoder);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipeline);
    return out;
}

static void free_output(NvDsObjEncOutParams *out)
{
    free(out->outBuffer);
    free(out);
}

/* batch_id is checked against the batch's slots, not numFilled: the Apache
 * DS caller src/utils/nvll_osd/nvll_obb.cpp encodes a freshly created
 * one-frame surface, whose numFilled is still 0 (nvbufsurface.h). */
static bool geometry(NvDsObjEncUsrArgs *args, NvBufSurface *surface, NvDsObjectMeta *obj,
                     NvDsFrameMeta *frame, NvBufSurfTransformRect *crop, uint32_t *width,
                     uint32_t *height)
{
    if (!args || !surface || !surface->surfaceList || !frame || (!args->isFrame && !obj) ||
        (!args->saveImg && !args->attachUsrMeta) || frame->batch_id >= surface->batchSize ||
        args->quality < 0 || args->quality > 100 ||
        (args->attachUsrMeta && !frame->base_meta.batch_meta))
        return false;
    /* An NVMM batch that fell back to host memory maps to pixels, not to a
     * descriptor. Refuse such a pointer before following surfaceList. */
    if ((unsigned)surface->memType > NVBUF_MEM_CUDA_ARRAY ||
        surface->numFilled > surface->batchSize)
        return false;
    if (args->saveImg && args->fileNameImg[0] && !memchr(args->fileNameImg, 0, FILE_NAME_SIZE))
        return false;
    NvBufSurfaceParams *src = &surface->surfaceList[frame->batch_id];
    if (!src->width || !src->height)
        return false;
    *crop =
        (NvBufSurfTransformRect){.left = 0, .top = 0, .width = src->width, .height = src->height};
    if (!args->isFrame) {
        NvOSD_RectParams *rect = &obj->rect_params;
        if (!isfinite(rect->left) || !isfinite(rect->top) || !isfinite(rect->width) ||
            !isfinite(rect->height) || rect->left < 0 || rect->top < 0 || rect->width < 1 ||
            rect->height < 1 || rect->left >= src->width || rect->top >= src->height)
            return false;
        crop->left = (uint32_t)rect->left;
        crop->top = (uint32_t)rect->top;
        crop->width = (uint32_t)rect->width;
        crop->height = (uint32_t)rect->height;
        if (!crop->width || !crop->height || crop->width > src->width - crop->left ||
            crop->height > src->height - crop->top)
            return false;
    }
    *width = crop->width;
    *height = crop->height;
    if (args->scaleImg) {
        if (args->scaledWidth < 1 || args->scaledHeight < 1 ||
            (uint32_t)args->scaledWidth > src->width || (uint32_t)args->scaledHeight > src->height)
            return false;
        *width = (uint32_t)args->scaledWidth;
        *height = (uint32_t)args->scaledHeight;
    }
    return true;
}

static NvBufSurface *stage_rgb(NvBufSurface *surface, NvDsFrameMeta *frame,
                               const NvBufSurfTransformRect *crop, uint32_t width, uint32_t height)
{
    NvBufSurfaceParams *src = &surface->surfaceList[frame->batch_id];
    NvBufSurfaceCreateParams cp = {0};
    cp.width = width;
    cp.height = height;
    cp.memType = NVBUF_MEM_SYSTEM;
    cp.layout = NVBUF_LAYOUT_PITCH;
    cp.colorFormat = NVBUF_COLOR_FORMAT_RGB;
    NvBufSurface *rgb = NULL;
    if (NvBufSurfaceCreate(&rgb, 1, &cp) != 0)
        return NULL;
    /* The public NvBufSurface header cannot be copied: Map requires its
     * private allocation state. Use a real one-frame host surface. */
    NvBufSurfaceCreateParams source_cp = cp;
    source_cp.width = src->width;
    source_cp.height = src->height;
    source_cp.colorFormat = src->colorFormat;
    NvBufSurface *one = NULL;
    if (NvBufSurfaceCreate(&one, 1, &source_cp) != 0) {
        NvBufSurfaceDestroy(rgb);
        return NULL;
    }
    one->numFilled = 1; /* the staged frame; created surfaces start empty */
    bool mapped_src = NvBufSurfaceMap(surface, (int)frame->batch_id, -1, NVBUF_MAP_READ) == 0;
    bool mapped_one = mapped_src && NvBufSurfaceMap(one, 0, -1, NVBUF_MAP_WRITE) == 0;
    bool copied = mapped_one && NvBufSurfaceSyncForCpu(surface, (int)frame->batch_id, -1) == 0;
    NvBufSurfaceParams *staged = &one->surfaceList[0];
    if (copied && src->planeParams.num_planes != staged->planeParams.num_planes)
        copied = false;
    for (unsigned p = 0; copied && p < src->planeParams.num_planes; p++) {
        size_t bytes = (size_t)src->planeParams.width[p] * src->planeParams.bytesPerPix[p];
        if (!src->mappedAddr.addr[p] || !staged->mappedAddr.addr[p] ||
            bytes > src->planeParams.pitch[p] || bytes > staged->planeParams.pitch[p] ||
            src->planeParams.height[p] != staged->planeParams.height[p]) {
            copied = false;
            break;
        }
        for (unsigned y = 0; y < src->planeParams.height[p]; y++)
            memcpy((uint8_t *)staged->mappedAddr.addr[p] + (size_t)y * staged->planeParams.pitch[p],
                   (uint8_t *)src->mappedAddr.addr[p] + (size_t)y * src->planeParams.pitch[p],
                   bytes);
    }
    if (mapped_src)
        NvBufSurfaceUnMap(surface, (int)frame->batch_id, -1);
    if (mapped_one)
        NvBufSurfaceUnMap(one, 0, -1);
    if (!copied) {
        NvBufSurfaceDestroy(one);
        NvBufSurfaceDestroy(rgb);
        return NULL;
    }
    NvBufSurfTransformRect dst_rect = {.left = 0, .top = 0, .width = width, .height = height};
    NvBufSurfTransformRect src_rect = *crop;
    NvBufSurfTransformParams tp = {0};
    tp.transform_flag = NVBUFSURF_TRANSFORM_CROP_SRC | NVBUFSURF_TRANSFORM_CROP_DST |
                        NVBUFSURF_TRANSFORM_ALLOW_ODD_CROP;
    tp.src_rect = &src_rect;
    tp.dst_rect = &dst_rect;
    bool transformed = NvBufSurfTransform(one, rgb, &tp) == NvBufSurfTransformError_Success;
    NvBufSurfaceDestroy(one);
    if (!transformed) {
        NvBufSurfaceDestroy(rgb);
        return NULL;
    }
    return rgb;
}

static bool encode_one(EncodeJob *job)
{
    if (NvBufSurfaceMap(job->rgb, 0, 0, NVBUF_MAP_READ) != 0)
        return false;
    struct timespec start = {0}, end = {0};
    if (job->calc_encode_time)
        clock_gettime(CLOCK_MONOTONIC, &start);
    NvDsObjEncOutParams *out = encode_va_jpeg(&job->rgb->surfaceList[0], job->quality);
    if (!out)
        out = encode_rgb(&job->rgb->surfaceList[0], job->quality);
    if (job->calc_encode_time) {
        clock_gettime(CLOCK_MONOTONIC, &end);
        double ms =
            (end.tv_sec - start.tv_sec) * 1000.0 + (end.tv_nsec - start.tv_nsec) / 1000000.0;
        fprintf(stderr, "nvds_obj_enc_process: JPEG encode time %.3f ms\n", ms);
    }
    NvBufSurfaceUnMap(job->rgb, 0, 0);
    if (!out)
        return false;
    bool success = true;
    if (job->save_img) {
        FILE *file = fopen(job->filename, "wb");
        if (!file)
            success = false;
        else {
            success = fwrite(out->outBuffer, 1, (size_t)out->outLen, file) == out->outLen;
            if (fclose(file) != 0)
                success = false;
        }
    }
    if (job->output) {
        pthread_mutex_lock(&job->output->mutex);
        job->output->params = *out;
        pthread_mutex_unlock(&job->output->mutex);
        free(out);
    }
    else
        free_output(out);
    return success;
}

/* The generated name is at most about 190 bytes (three ints, two unsigned
 * dimensions and a MAX_LABEL_SIZE label), so FILE_NAME_SIZE always holds it. */
static void build_filename(char filename[FILE_NAME_SIZE], const NvDsObjEncUsrArgs *args,
                           NvDsObjectMeta *obj, NvDsFrameMeta *frame, uint32_t width,
                           uint32_t height)
{
    if (!args->saveImg)
        return;
    if (args->fileNameImg[0]) {
        memcpy(filename, args->fileNameImg, FILE_NAME_SIZE);
        return;
    }
    char label[MAX_LABEL_SIZE + 1] = "FRAME";
    if (!args->isFrame) {
        size_t i = 0;
        for (; i < MAX_LABEL_SIZE && obj->obj_label[i]; i++) {
            unsigned char ch = (unsigned char)obj->obj_label[i];
            label[i] = isalnum(ch) ? (char)ch : '_';
        }
        label[i] = 0;
        if (!i)
            strcpy(label, "OBJECT");
    }
    snprintf(filename, FILE_NAME_SIZE, "%d_%u_%d_%s_%ux%u.jpg", frame->frame_num, frame->source_id,
             args->objNum, label, width, height);
}

static void *encode_worker(void *userdata)
{
    NvDsObjEncCtxHandle ctx = userdata;
    for (;;) {
        pthread_mutex_lock(&ctx->mutex);
        while (!ctx->head && !ctx->stopping)
            pthread_cond_wait(&ctx->drained, &ctx->mutex);
        if (!ctx->head && ctx->stopping) {
            pthread_mutex_unlock(&ctx->mutex);
            break;
        }
        EncodeJob *job = ctx->head;
        ctx->head = job->next;
        if (!ctx->head)
            ctx->tail = NULL;
        pthread_mutex_unlock(&ctx->mutex);
        if (!encode_one(job))
            fprintf(stderr, "nvds_obj_enc_process: queued encode failed\n");
        NvBufSurfaceDestroy(job->rgb);
        output_unref(job->output);
        free(job);
        pthread_mutex_lock(&ctx->mutex);
        ctx->pending--;
        pthread_cond_broadcast(&ctx->drained);
        pthread_mutex_unlock(&ctx->mutex);
    }
    return NULL;
}

NvDsObjEncCtxHandle nvds_obj_enc_create_context(int gpu_id)
{
    NvDsObjEncCtxHandle ctx = calloc(1, sizeof(*ctx));
    if (!ctx)
        return NULL;
    ctx->gpu_id = gpu_id;
    if (pthread_mutex_init(&ctx->mutex, NULL) != 0) {
        free(ctx);
        return NULL;
    }
    if (pthread_cond_init(&ctx->drained, NULL) != 0) {
        pthread_mutex_destroy(&ctx->mutex);
        free(ctx);
        return NULL;
    }
    if (pthread_create(&ctx->worker, NULL, encode_worker, ctx) != 0) {
        pthread_cond_destroy(&ctx->drained);
        pthread_mutex_destroy(&ctx->mutex);
        free(ctx);
        return NULL;
    }
    return ctx;
}

bool nvds_obj_enc_process(NvDsObjEncCtxHandle ctx, NvDsObjEncUsrArgs *args, NvBufSurface *surface,
                          NvDsObjectMeta *obj, NvDsFrameMeta *frame)
{
    NvBufSurfTransformRect crop;
    uint32_t width, height;
    if (!ctx || !geometry(args, surface, obj, frame, &crop, &width, &height))
        return false;
    EncodeJob *job = calloc(1, sizeof(*job));
    if (!job)
        return false;
    job->quality = args->quality;
    job->save_img = args->saveImg;
    job->calc_encode_time = args->calcEncodeTime;
    build_filename(job->filename, args, obj, frame, width, height);
    /* Snapshot and transform pixels before returning to the caller. The worker
     * only owns this surface; it never dereferences caller-owned metadata. */
    job->rgb = stage_rgb(surface, frame, &crop, width, height);
    if (!job->rgb) {
        free(job);
        return false;
    }
    if (args->attachUsrMeta) {
        job->output = output_new();
        if (!job->output) {
            NvBufSurfaceDestroy(job->rgb);
            free(job);
            return false;
        }
    }
    /* The header gives process no use of a context being destroyed, so the
     * worker is never stopping here. */
    pthread_mutex_lock(&ctx->mutex);
    if (job->output) {
        NvDsBatchMeta *batch = frame->base_meta.batch_meta;
        nvds_acquire_meta_lock(batch);
        NvDsUserMeta *meta = nvds_acquire_user_meta_from_pool(batch);
        if (!meta) {
            nvds_release_meta_lock(batch);
            pthread_mutex_unlock(&ctx->mutex);
            output_unref(job->output);
            NvBufSurfaceDestroy(job->rgb);
            free(job);
            return false;
        }
        meta->user_meta_data = &job->output->params;
        meta->base_meta.meta_type = NVDS_CROP_IMAGE_META;
        meta->base_meta.copy_func = copy_output;
        meta->base_meta.release_func = release_output;
        output_ref(job->output); /* metadata and worker own independent refs */
        if (args->isFrame)
            nvds_add_user_meta_to_frame(frame, meta);
        else
            nvds_add_user_meta_to_obj(obj, meta);
        nvds_release_meta_lock(batch);
    }
    if (ctx->tail)
        ctx->tail->next = job;
    else
        ctx->head = job;
    ctx->tail = job;
    ctx->pending++;
    pthread_cond_signal(&ctx->drained);
    pthread_mutex_unlock(&ctx->mutex);
    return true;
}

void nvds_obj_enc_finish(NvDsObjEncCtxHandle ctx)
{
    if (!ctx)
        return;
    pthread_mutex_lock(&ctx->mutex);
    while (ctx->pending)
        pthread_cond_wait(&ctx->drained, &ctx->mutex);
    pthread_mutex_unlock(&ctx->mutex);
}

void nvds_obj_enc_destroy_context(NvDsObjEncCtxHandle ctx)
{
    if (!ctx)
        return;
    nvds_obj_enc_finish(ctx);
    pthread_mutex_lock(&ctx->mutex);
    ctx->stopping = true;
    pthread_cond_signal(&ctx->drained);
    pthread_mutex_unlock(&ctx->mutex);
    pthread_join(ctx->worker, NULL);
    pthread_cond_destroy(&ctx->drained);
    pthread_mutex_destroy(&ctx->mutex);
    free(ctx);
}
