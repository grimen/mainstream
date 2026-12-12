/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Contract: two distinct VA/DMABUF inputs survive mux -> convert -> real
 * inference, including every batch slot, without mapping host video/surfaces.
 * Fixtures may upload, and assertions may download; the streaming path may not.
 * Run with HIP_VISIBLE_DEVICES=0 and =1 to test each render node independently.
 * Explicit hardware gate: missing HIP/VA/MIGraphX is a FAILURE, never a skip. */
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/dma-buf.h>
#include <gst/app/gstappsrc.h>
#include <hip/hip_runtime_api.h>
#include "gstnvstreammux.h"
#include "gstnvvideoconvert.h"
#include "gstnvinfer.h"
#include "gstnvdsmeta.h"
#include "mux_hip.h"
#include "convert.h"
#include "nvinfer_engine.h"
#include "nvinfer_preproc_hip.h"
#include "resident_model.h"

static atomic_int failures, monitoring, surface_maps, video_maps, host_preproc, inferences;
static unsigned batches, frames;
#define ROUNDS 4
static int imported;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL: %s\n", m);                                                      \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

int __real_NvBufSurfaceMap(NvBufSurface *, int, int, NvBufSurfaceMemMapFlags);
int __wrap_NvBufSurfaceMap(NvBufSurface *s, int i, int p, NvBufSurfaceMemMapFlags f)
{
    if (monitoring)
        surface_maps++;
    return __real_NvBufSurfaceMap(s, i, p, f);
}
gboolean __real_gst_video_frame_map(GstVideoFrame *, const GstVideoInfo *, GstBuffer *,
                                    GstMapFlags);
gboolean __wrap_gst_video_frame_map(GstVideoFrame *v, const GstVideoInfo *i, GstBuffer *b,
                                    GstMapFlags f)
{
    if (monitoring)
        video_maps++;
    return __real_gst_video_frame_map(v, i, b, f);
}
static void count_preproc(const NvInferPreprocHipJob *j)
{
    if (monitoring) {
        inferences++;
        if (!j->src_device || !j->dst_device)
            host_preproc++;
    }
}
int __real_nvinfer_preproc_nv12_hip(const NvInferPreprocHipJob *);
int __wrap_nvinfer_preproc_nv12_hip(const NvInferPreprocHipJob *j)
{
    count_preproc(j);
    return __real_nvinfer_preproc_nv12_hip(j);
}
/* Batched primary preprocessing queues each slot on the stream. */
int __real_nvinfer_preproc_nv12_hip_async(const NvInferPreprocHipJob *);
int __wrap_nvinfer_preproc_nv12_hip_async(const NvInferPreprocHipJob *j)
{
    count_preproc(j);
    return __real_nvinfer_preproc_nv12_hip_async(j);
}

static GstBuffer *input(unsigned source, unsigned round)
{
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *s = NULL;
    p.width = 64;
    p.height = 48;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0, "VA/DMABUF input allocation");
    if (!s)
        return NULL;
    s->numFilled = 1;
    CHECK(NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_WRITE) == 0, "fixture upload map");
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
    CHECK(ioctl((int)sp->bufferDesc, DMA_BUF_IOCTL_SYNC, &sync) == 0, "real dma-buf");
    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
    CHECK(ioctl((int)sp->bufferDesc, DMA_BUF_IOCTL_SYNC, &sync) == 0, "dma-buf sync end");
    for (unsigned plane = 0; plane < 2; plane++) {
        if (!sp->mappedAddr.addr[plane]) {
            NvBufSurfaceDestroy(s);
            return NULL;
        }
        for (unsigned y = 0; y < sp->planeParams.height[plane]; y++)
            memset((char *)sp->mappedAddr.addr[plane] + y * sp->planeParams.pitch[plane],
                   plane ? 128 : (source ? 145 : 81),
                   sp->planeParams.width[plane] * sp->planeParams.bytesPerPix[plane]);
    }
    NvBufSurfaceUnMap(s, 0, -1);
    CHECK(NvBufSurfaceSyncForDevice(s, 0, -1) == 0, "fixture sync");
    if (imported) {
        NvBufSurfaceMapParams mp = {0};
        NvBufSurface *copy = NULL;
        CHECK(NvBufSurfaceGetMapParams(s, 0, &mp) == 0, "export input map parameters");
        CHECK(NvBufSurfaceImport(&copy, &mp) == 0, "import independent VA/DMABUF input");
        NvBufSurfaceDestroy(s);
        if (!copy)
            return NULL;
        s = copy;
        s->numFilled = 1;
    }
    /* Empty GstBuffer: the only pixels are on the device, never a host shadow. */
    GstBuffer *b = gst_buffer_new();
    gst_nv_convert_attach_surface(b, s);
    GST_BUFFER_PTS(b) = round * (GST_SECOND / 30);
    GST_BUFFER_DURATION(b) = GST_SECOND / 30;
    return b;
}

static GstPadProbeReturn inspect(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    GstBuffer *b = GST_PAD_PROBE_INFO_BUFFER(info);
    NvBufSurface *s = gst_nv_convert_peek_surface(b);
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(b);
    CHECK(s && s->memType == NVBUF_MEM_CUDA_DEVICE, "device surface at every stage");
    CHECK(s && s->numFilled == 2 && s->batchSize >= 2, "both batch slots survive");
    CHECK(bm && bm->num_frames_in_batch == 2, "both frame metadata records survive");
    if (!s || !bm)
        return GST_PAD_PROBE_OK;
    for (NvDsFrameMetaList *l = bm->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *f = l->data;
        CHECK(f->batch_id < s->numFilled, "metadata slot exists");
        if (f->batch_id >= s->numFilled)
            continue;
        NvBufSurfaceParams *sp = &s->surfaceList[f->batch_id];
        CHECK(NvBufSurfaceMapCudaBuffer(s, (int)f->batch_id) == 0, "HIP import");
        unsigned char y = 0;
        CHECK(sp->mappedAddr.cudaPtr != NULL, "device pointer");
        if (sp->mappedAddr.cudaPtr)
            CHECK(hipMemcpy(&y, sp->mappedAddr.cudaPtr, 1, hipMemcpyDeviceToHost) == hipSuccess,
                  "assertion pixel download");
        int expected_pixel = sp->colorFormat == NVBUF_COLOR_FORMAT_RGBA ? (f->source_id ? 150 : 76)
                                                                        : (f->source_id ? 145 : 81);
        CHECK(y == expected_pixel, "source-specific pixels retained");
        NvBufSurfaceUnMapCudaBuffer(s, (int)f->batch_id);
        if (data) {
            CHECK(f->num_obj_meta == 1 && f->obj_meta_list, "real model produced metadata");
            /* DS full-frame classification: the result is the classifier
             * meta's label probability, on a class_id -1 object. */
            if (f->obj_meta_list) {
                NvDsObjectMeta *o = f->obj_meta_list->data;
                NvDsClassifierMeta *cm =
                    o->classifier_meta_list ? o->classifier_meta_list->data : NULL;
                NvDsLabelInfo *li = cm && cm->label_info_list ? cm->label_info_list->data : NULL;
                /* Neutral chroma: documented BT.601 limited-range levels. */
                float expected = (f->source_id ? 150.f : 76.f) / 255.f;
                CHECK(o->class_id == -1 && li != NULL, "classifier meta on the frame object");
                CHECK(li && fabsf(li->result_prob - expected) < .002f,
                      "model consumed correct batch slot");
            }
            frames++;
        }
    }
    if (data)
        batches++;
    return GST_PAD_PROBE_OK;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    const char *format = argc > 1 ? argv[1] : "NV12";
    int flip = argc > 2 ? atoi(argv[2]) : 2;
    imported = argc > 3 && strcmp(argv[3], "imported") == 0;
    int n = 0;
    CHECK(hipGetDeviceCount(&n) == hipSuccess && n > 0, "required AMD HIP device");
    if (failures)
        return 1;
    CHECK(gst_nvmultistream_register(NULL), "register mux");
    CHECK(gst_nvvideoconvert_register(NULL), "register convert");
    CHECK(gst_nvinfer_register(NULL), "register nvinfer");
    char dir[] = "/tmp/mainstream-resident-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "temporary directory");
    char model[256], cfg[256];
    snprintf(model, sizeof model, "%s/identity.onnx", dir);
    snprintf(cfg, sizeof cfg, "%s/infer.txt", dir);
    FILE *file = fopen(model, "wb");
    CHECK(file != NULL, "model file");
    if (!file)
        return 1;
    CHECK(fwrite(resident_model, 1, sizeof resident_model, file) == sizeof resident_model,
          "model write");
    fclose(file);
    file = fopen(cfg, "w");
    CHECK(file != NULL, "config file");
    if (!file)
        return 1;
    fprintf(file,
            "[property]\nonnx-file=%s\nbatch-size=1\nnetwork-mode=0\nnetwork-type=1\n"
            "infer-dims=3;8;8\nnet-scale-factor=0.00392156862745\n"
            "gie-unique-id=1\n",
            model);
    fclose(file);
    GstBuffer *inputs[ROUNDS][2];
    for (unsigned r = 0; r < ROUNDS; r++) {
        inputs[r][0] = input(0, r);
        inputs[r][1] = input(1, r);
        if (!inputs[r][0] || !inputs[r][1] || failures)
            return 1;
    }
    char *desc = g_strdup_printf(
        "appsrc name=a format=time ! video/x-raw,format=NV12,width=64,height=48,framerate=30/1 ! "
        "mux.sink_0 "
        "appsrc name=b format=time ! video/x-raw,format=NV12,width=64,height=48,framerate=30/1 ! "
        "mux.sink_1 "
        "nvstreammux name=mux batch-size=2 width=32 height=24 batched-push-timeout=5000000 ! "
        "nvvideoconvert name=conv disable-passthrough=true flip-method=%d ! "
        "video/x-raw,format=%s ! nvinfer name=inf config-file-path=%s ! fakesink sync=false",
        flip, format, cfg);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe && !err, "pipeline constructed");
    if (err) {
        fprintf(stderr, "%s\n", err->message);
        return 1;
    }
    const char *names[] = {"mux", "conv", "inf"};
    for (unsigned i = 0; i < 3; i++) {
        GstElement *e = gst_bin_get_by_name(GST_BIN(pipe), names[i]);
        GstPad *pad = gst_element_get_static_pad(e, "src");
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, inspect, i == 2 ? pipe : NULL, NULL);
        gst_object_unref(pad);
        gst_object_unref(e);
    }
    monitoring = 1;
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    for (unsigned i = 0; i < 2; i++) {
        GstElement *e = gst_bin_get_by_name(GST_BIN(pipe), i ? "b" : "a");
        for (unsigned r = 0; r < ROUNDS; r++)
            CHECK(gst_app_src_push_buffer(GST_APP_SRC(e), inputs[r][i]) == GST_FLOW_OK,
                  "push device buffer");
        CHECK(gst_app_src_end_of_stream(GST_APP_SRC(e)) == GST_FLOW_OK, "input EOS");
        gst_object_unref(e);
    }
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *m =
        gst_bus_timed_pop_filtered(bus, 60 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS, "output EOS");
    if (m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
        gchar *debug = NULL;
        gst_message_parse_error(m, &err, &debug);
        fprintf(stderr, "%s: %s\n", err->message, debug ? debug : "");
        g_clear_error(&err);
        g_free(debug);
    }
    if (m)
        gst_message_unref(m);
    gst_element_set_state(pipe, GST_STATE_NULL);
    monitoring = 0;
    gst_object_unref(bus);
    gst_object_unref(pipe);
    CHECK(batches == ROUNDS && frames == 2 * ROUNDS, "every two-source batch inferred");
    CHECK(surface_maps == 0, "zero host NvBufSurface maps during streaming");
    CHECK(video_maps == 0, "zero host GstVideoFrame maps during streaming");
    CHECK(inferences == 2 * ROUNDS && host_preproc == 0, "every slot preprocessed D2D");
    CHECK(nvinfer_engine_last_input_device() == 1, "MIGraphX received device tensor");
    CHECK(nvinfer_engine_input_tensor_d2h_count() == 0, "no input tensor download");
    CHECK(gst_nv_mux_hip_h2d_count() == 0 && gst_nv_mux_hip_d2h_count() == 0, "mux no host copies");
    CHECK(gst_nv_hip_h2d_count() == 0 && gst_nv_hip_d2h_count() == 0, "convert no host copies");
    printf("resident: batches=%u frames=%u inference=%d surface_maps=%d video_maps=%d "
           "host_preproc=%d failures=%d\n",
           batches, frames, inferences, surface_maps, video_maps, host_preproc, failures);
    unlink(cfg);
    unlink(model);
    rmdir(dir);
    return failures ? 1 : 0;
}
