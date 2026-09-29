/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Public nvdsucx video contract: an NVMM surface survives the UCX transport,
 * including its chroma plane, destination memory type, and timestamp. */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>

#include "gstnvdsucx.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

static guint16 free_port(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr = {0};
    socklen_t len = sizeof(addr);
    guint16 port = 0;
    if (fd < 0)
        return 0;
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0 &&
        getsockname(fd, (struct sockaddr *)&addr, &len) == 0)
        port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

static void surface_free(gpointer data)
{
    NvBufSurfaceDestroy(data);
}

static NvBufSurface *make_surface(void)
{
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *s = NULL;
    NvBufSurfaceParams *sp;
    guint y, i;
    p.gpuId = 0;
    p.width = 32;
    p.height = 32;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    if (NvBufSurfaceCreate(&s, 2, &p) != 0 || !s)
        return NULL;
    for (i = 0; i < 2; i++) {
        if (NvBufSurfaceMap(s, (int)i, -1, NVBUF_MAP_WRITE) != 0) {
            NvBufSurfaceDestroy(s);
            return NULL;
        }
        sp = &s->surfaceList[i];
        for (y = 0; y < sp->planeParams.height[0]; y++)
            memset((guint8 *)sp->mappedAddr.addr[0] + y * sp->planeParams.pitch[0],
                   i == 0 ? 99 : 51, 32);
        for (y = 0; y < sp->planeParams.height[1]; y++)
            memset((guint8 *)sp->mappedAddr.addr[1] + y * sp->planeParams.pitch[1],
                   i == 0 ? 173 : 91, 32);
        NvBufSurfaceUnMap(s, (int)i, -1);
        if (NvBufSurfaceSyncForDevice(s, (int)i, -1) != 0) {
            NvBufSurfaceDestroy(s);
            return NULL;
        }
    }
    s->numFilled = 2;
    return s;
}

int main(int argc, char **argv)
{
    GstElement *sender = NULL, *receiver = NULL, *appsrc = NULL, *appsink = NULL, *ss = NULL;
    GstSample *sample = NULL;
    GstBuffer *buf;
    NvBufSurface *s, *got;
    GError *err = NULL;
    gchar *launch;
    guint16 port;
    int fail = 0;
    gst_init(&argc, &argv);
    if (!gst_nvdsucx_register(NULL))
        return 1;
    if (!gst_nvdsucx_have_ucx()) {
        puts("SKIP OSS UCX unavailable");
        return 0;
    }
    s = make_surface();
    if (!s) {
        puts("SKIP HIP NvBufSurface unavailable");
        return 0;
    }
    port = free_port();
    if (!port) {
        NvBufSurfaceDestroy(s);
        return 1;
    }
    launch = g_strdup_printf("appsrc name=up is-live=false format=time "
                             "caps=video/x-raw,format=NV12,width=32,height=32,framerate=30/1 ! "
                             "nvdsucxserversink name=ss addr=127.0.0.1 port=%u "
                             "nvbuf-batch-size=2 sync=false async=false",
                             port);
    sender = gst_parse_launch(launch, &err);
    g_free(launch);
    if (!sender) {
        fprintf(stderr, "sender: %s\n", err ? err->message : "parse failed");
        NvBufSurfaceDestroy(s);
        return 1;
    }
    appsrc = gst_bin_get_by_name(GST_BIN(sender), "up");
    ss = gst_bin_get_by_name(GST_BIN(sender), "ss");
    if (gst_element_set_state(sender, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        fail++;
    launch = g_strdup_printf("nvdsucxclientsrc addr=127.0.0.1 port=%u "
                             "buf-type=0 gpu-id=0 nvbuf-memory-type=2 nvbuf-batch-size=2 ! "
                             "appsink name=down sync=false",
                             port);
    receiver = gst_parse_launch(launch, &err);
    g_free(launch);
    if (!receiver || gst_element_set_state(receiver, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        fail++;
    if (receiver)
        appsink = gst_bin_get_by_name(GST_BIN(receiver), "down");
    buf = gst_buffer_new_allocate(NULL, 32 * 32 * 3 / 2, NULL);
    gst_buffer_memset(buf, 0, 0, 32 * 32 * 3 / 2);
    GST_BUFFER_PTS(buf) = 123456789;
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              s, surface_free);
    {
        NvDsBatchMeta *batch = nvds_create_batch_meta(2);
        for (guint i = 0; i < 2; i++) {
            NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
            frame->source_id = i == 0 ? 11 : 22;
            frame->batch_id = i;
            frame->frame_num = i + 7;
            nvds_add_frame_meta_to_batch(batch, frame);
            if (i == 0) {
                NvDsObjectMeta *object = nvds_acquire_obj_meta_from_pool(batch);
                object->class_id = 3;
                g_strlcpy(object->obj_label, "surface-object", MAX_LABEL_SIZE);
                nvds_add_obj_meta_to_frame(frame, object, NULL);
            }
        }
        gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
    }
    if (!fail && gst_app_src_push_buffer(GST_APP_SRC(appsrc), buf) != GST_FLOW_OK)
        fail++;
    else if (fail)
        gst_buffer_unref(buf);
    if (!fail)
        sample = gst_app_sink_try_pull_sample(GST_APP_SINK(appsink), 5 * GST_SECOND);
    if (!sample) {
        fprintf(stderr, "UCX receiver did not produce a video sample\n");
        fail++;
    }
    if (ss && strcmp(gst_nvdsucx_io_backend_name(ss), "ucx") != 0) {
        fprintf(stderr, "video surface did not use OSS UCX\n");
        fail++;
    }
    if (sample) {
        GstBuffer *out = gst_sample_get_buffer(sample);
        got = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(out),
                                        g_quark_from_static_string("nvbufsurface"));
        if (!got || got->memType != NVBUF_MEM_CUDA_DEVICE || got->numFilled != 2 ||
            GST_BUFFER_PTS(out) != 123456789) {
            fprintf(stderr, "UCX receiver lost surface, destination memory type, or PTS\n");
            fail++;
        }
        else {
            for (guint i = 0; i < 2; i++) {
                NvBufSurfaceParams *sp = &got->surfaceList[i];
                guint8 *yp, *uv;
                if (NvBufSurfaceSyncForCpu(got, (int)i, -1) != 0 ||
                    NvBufSurfaceMap(got, (int)i, -1, NVBUF_MAP_READ) != 0) {
                    fprintf(stderr, "UCX destination surface slot %u cannot be mapped\n", i);
                    fail++;
                    continue;
                }
                yp = sp->mappedAddr.addr[0];
                uv = sp->mappedAddr.addr[1];
                if (!yp || !uv || yp[sp->planeParams.pitch[0] + 1] != (i == 0 ? 99 : 51) ||
                    uv[sp->planeParams.pitch[1] + 1] != (i == 0 ? 173 : 91)) {
                    fprintf(stderr, "UCX receiver lost Y/UV pixels in slot %u\n", i);
                    fail++;
                }
                NvBufSurfaceUnMap(got, (int)i, -1);
            }
        }
        {
            NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(out);
            NvDsFrameMeta *first =
                batch && batch->frame_meta_list ? batch->frame_meta_list->data : NULL;
            NvDsFrameMeta *second = batch && batch->frame_meta_list && batch->frame_meta_list->next
                                        ? batch->frame_meta_list->next->data
                                        : NULL;
            NvDsObjectMeta *object =
                first && first->obj_meta_list ? first->obj_meta_list->data : NULL;
            if (!batch || batch->num_frames_in_batch != 2 || !first || !second ||
                first->source_id != 11 || second->source_id != 22 || first->batch_id != 0 ||
                second->batch_id != 1 || !object ||
                strcmp(object->obj_label, "surface-object") != 0) {
                fprintf(stderr, "UCX receiver lost batched frame/object metadata\n");
                fail++;
            }
        }
        gst_sample_unref(sample);
    }
    if (appsrc)
        gst_app_src_end_of_stream(GST_APP_SRC(appsrc));
    if (sender)
        gst_element_set_state(sender, GST_STATE_NULL);
    if (receiver)
        gst_element_set_state(receiver, GST_STATE_NULL);
    if (appsink)
        gst_object_unref(appsink);
    if (appsrc)
        gst_object_unref(appsrc);
    if (ss)
        gst_object_unref(ss);
    if (sender)
        gst_object_unref(sender);
    if (receiver)
        gst_object_unref(receiver);
    g_clear_error(&err);
    if (!fail)
        puts("nvdsucx_surface: surface Y/UV and HIP destination preserved over OSS UCX");
    return fail ? 1 : 0;
}
