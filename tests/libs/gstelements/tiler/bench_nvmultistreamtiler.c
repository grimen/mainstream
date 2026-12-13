/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvmultistreamtiler microbenchmark: frames per second of the element alone
 * on a CUDA_DEVICE RGBA batch (1920x1080 slots by default) tiled into a
 * 1920x1080 RGBA output, for a system-memory peer and a memory:NVMM peer.
 * The same input batch is pushed again and again; the peer drops each
 * output at once. Not a CTest case: the numbers are acceptance evidence.
 *
 *   bench_nvmultistreamtiler [--plugin PATH] [--seconds S] [--batch N]...
 *                            [--input linear|va|both] [--output system|nvmm|both]
 *
 * --plugin loads the element from a built gstnvmultistreamtiler.so (for
 * example an origin/main build) instead of the copy linked in here, so one
 * binary measures both. A build whose src cannot negotiate memory:NVMM
 * reports that output as unsupported.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvmultistreamtiler.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

typedef struct {
    GAsyncQueue *q;
    guint64 frames;
} Sink;

static GstFlowReturn sink_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    Sink *s = gst_pad_get_element_private(pad);
    (void)parent;
    s->frames++;
    gst_buffer_unref(buf);
    return GST_FLOW_OK;
}

static gboolean sink_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    (void)pad;
    (void)parent;
    gst_event_unref(event);
    return TRUE;
}

static GstStaticPadTemplate nvmm_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/x-raw(memory:NVMM), format=(string)RGBA"));
static GstStaticPadTemplate sys_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("video/x-raw, format=(string)RGBA"));

static void surface_free(gpointer p)
{
    NvBufSurfaceDestroy((NvBufSurface *)p);
}

static GstBuffer *make_batch(guint w, guint h, guint n, gboolean contiguous)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    p.isContiguous = contiguous;
    NvBufSurface *s = NULL;
    if (NvBufSurfaceCreate(&s, n, &p) != 0 || s->memType != NVBUF_MEM_CUDA_DEVICE) {
        if (s)
            NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = n;
    for (guint i = 0; i < n; i++)
        if (NvBufSurfaceMemSet(s, (int)i, -1, (uint8_t)(20 + 13 * i)) != 0) {
            NvBufSurfaceDestroy(s);
            return NULL;
        }
    GstBuffer *buf = gst_buffer_new_wrapped_full(0, s, sizeof(*s), 0, sizeof(*s), s, surface_free);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              s, NULL);
    NvDsBatchMeta *bm = nvds_create_batch_meta(n);
    for (guint i = 0; i < n; i++) {
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->pad_index = i;
        fm->source_id = i;
        fm->batch_id = i;
        fm->pipeline_width = w;
        fm->pipeline_height = h;
        nvds_add_frame_meta_to_batch(bm, fm);
    }
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, bm, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
    return buf;
}

/* Returns frames per second, 0 if the tiler cannot run this configuration. */
static double run(guint batch, gboolean contiguous, gboolean nvmm, guint in_w, guint in_h,
                  guint out_w, guint out_h, double seconds, const char **why)
{
    guint cols = (guint)ceil(sqrt((double)batch));
    guint rows = (batch + cols - 1) / cols;
    GstElement *t = gst_element_factory_make("nvmultistreamtiler", NULL);
    double fps = 0;
    *why = NULL;
    if (!t) {
        *why = "no nvmultistreamtiler factory";
        return 0;
    }
    g_object_set(t, "rows", rows, "columns", cols, "width", out_w, "height", out_h, NULL);
    GstPad *sink = gst_element_get_static_pad(t, "sink");
    GstPad *src = gst_element_get_static_pad(t, "src");
    GstPad *push = gst_pad_new("src", GST_PAD_SRC);
    GstPad *recv = gst_pad_new_from_static_template(nvmm ? &nvmm_tmpl : &sys_tmpl, "sink");
    Sink ctx = {0};
    gst_pad_set_element_private(recv, &ctx);
    gst_pad_set_chain_function(recv, sink_chain);
    gst_pad_set_event_function(recv, sink_event);
    gst_pad_set_active(push, TRUE);
    gst_pad_set_active(recv, TRUE);
    GstBuffer *in = make_batch(in_w, in_h, batch, contiguous);
    GstCaps *caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", "width",
                                        G_TYPE_INT, (gint)in_w, "height", G_TYPE_INT, (gint)in_h,
                                        "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
    gst_caps_set_features(caps, 0, gst_caps_features_from_string("memory:NVMM"));
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!in)
        *why = "CUDA_DEVICE batch allocation failed";
    else if (gst_pad_link(push, sink) != GST_PAD_LINK_OK)
        *why = "sink link failed";
    else if (gst_pad_link(src, recv) != GST_PAD_LINK_OK)
        *why = nvmm ? "src cannot negotiate memory:NVMM (unsupported by this build)"
                    : "src link failed";
    else if (gst_element_set_state(t, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        *why = "PLAYING failed";
    else if (!gst_pad_push_event(push, gst_event_new_stream_start("bench")) ||
             !gst_pad_push_event(push, gst_event_new_caps(gst_caps_ref(caps))) ||
             !gst_pad_push_event(push, gst_event_new_segment(&seg)))
        *why = "caps not accepted";
    if (!*why) {
        for (guint i = 0; i < 10 && !*why; i++)
            if (gst_pad_push(push, gst_buffer_ref(in)) != GST_FLOW_OK)
                *why = "warm-up push failed";
    }
    if (!*why) {
        guint64 start_frames = ctx.frames;
        gint64 t0 = g_get_monotonic_time();
        gint64 limit = t0 + (gint64)(seconds * G_USEC_PER_SEC);
        gint64 now = t0;
        while (now < limit) {
            if (gst_pad_push(push, gst_buffer_ref(in)) != GST_FLOW_OK) {
                *why = "push failed";
                break;
            }
            now = g_get_monotonic_time();
        }
        guint64 frames = ctx.frames - start_frames;
        if (!*why && now > t0)
            fps = (double)frames * G_USEC_PER_SEC / (double)(now - t0);
    }
    gst_element_set_state(t, GST_STATE_NULL);
    gst_pad_set_active(push, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push);
    gst_object_unref(recv);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_caps_unref(caps);
    if (in)
        gst_buffer_unref(in);
    gst_object_unref(t);
    return fps;
}

int main(int argc, char **argv)
{
    const char *plugin = NULL;
    double seconds = 5.0;
    guint batches[8];
    guint n_batches = 0;
    const char *input = "both";
    const char *output = "both";
    guint in_w = 1920, in_h = 1080, out_w = 1920, out_h = 1080;
    gst_init(&argc, &argv);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--plugin") && i + 1 < argc)
            plugin = argv[++i];
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc)
            seconds = atof(argv[++i]);
        else if (!strcmp(argv[i], "--batch") && i + 1 < argc && n_batches < 8)
            batches[n_batches++] = (guint)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--input") && i + 1 < argc)
            input = argv[++i];
        else if (!strcmp(argv[i], "--output") && i + 1 < argc)
            output = argv[++i];
        else if (!strcmp(argv[i], "--in-size") && i + 2 < argc) {
            in_w = (guint)atoi(argv[++i]);
            in_h = (guint)atoi(argv[++i]);
        }
        else if (!strcmp(argv[i], "--out-size") && i + 2 < argc) {
            out_w = (guint)atoi(argv[++i]);
            out_h = (guint)atoi(argv[++i]);
        }
        else {
            fprintf(stderr,
                    "usage: %s [--plugin PATH] [--seconds S] [--batch N]... "
                    "[--input linear|va|both] [--output system|nvmm|both] "
                    "[--in-size W H] [--out-size W H]\n",
                    argv[0]);
            return 2;
        }
    }
    if (!n_batches) {
        batches[n_batches++] = 4;
        batches[n_batches++] = 16;
    }
    if (plugin) {
        GError *err = NULL;
        GstPlugin *p = gst_plugin_load_file(plugin, &err);
        if (!p) {
            fprintf(stderr, "cannot load %s: %s\n", plugin, err ? err->message : "?");
            g_clear_error(&err);
            return 2;
        }
        gst_object_unref(p);
    }
    else if (!gst_nvmultistreamtiler_register(NULL)) {
        fprintf(stderr, "cannot register nvmultistreamtiler\n");
        return 2;
    }
    printf("# nvmultistreamtiler bench: RGBA %ux%u slots -> %ux%u, %.1f s per case, element=%s\n",
           in_w, in_h, out_w, out_h, seconds, plugin ? plugin : "linked");
    int failures = 0;
    for (guint b = 0; b < n_batches; b++) {
        for (int c = 1; c >= 0; c--) {
            if ((c && !strcmp(input, "va")) || (!c && !strcmp(input, "linear")))
                continue;
            for (int o = 0; o < 2; o++) {
                if ((o && !strcmp(output, "system")) || (!o && !strcmp(output, "nvmm")))
                    continue;
                const char *why = NULL;
                double fps = run(batches[b], c, o, in_w, in_h, out_w, out_h, seconds, &why);
                if (why) {
                    printf("batch=%-3u input=%-6s output=%-6s unsupported: %s\n", batches[b],
                           c ? "linear" : "va", o ? "nvmm" : "system", why);
                    if (!o)
                        failures++;
                    continue;
                }
                printf("batch=%-3u input=%-6s output=%-6s fps=%9.1f ms_per_frame=%8.3f\n",
                       batches[b], c ? "linear" : "va", o ? "nvmm" : "system", fps,
                       fps > 0 ? 1000.0 / fps : 0.0);
            }
        }
    }
    return failures ? 1 : 0;
}
