/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Pad probes for the unmodified anomaly app. The app source is not edited.
 * --wrap=gst_element_factory_make attaches these after each named element
 * is created. Rows go to stderr so ctest -V keeps them. */
#include <gst/gst.h>
#include <gst/video/video.h>

#include "dsdirection_lib.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

GstElement *__real_gst_element_factory_make(const gchar *factoryname, const gchar *name);

static GMutex trace_mu;

static int env_int(const char *key)
{
    const char *value = g_getenv(key);
    return value ? atoi(value) : 0;
}

static void object_at(int frame, int *x, int *y)
{
    const char *motion = g_getenv("FLOW_ANOMALY_MOTION");
    int x0 = env_int("FLOW_ANOMALY_X0");
    int y0 = env_int("FLOW_ANOMALY_Y0");
    int step = env_int("FLOW_ANOMALY_STEP");

    *x = x0;
    *y = y0;
    if (!motion)
        return;
    if (strcmp(motion, "right") == 0)
        *x = x0 + step * frame;
    else if (strcmp(motion, "left") == 0)
        *x = x0 - step * frame;
    else if (strcmp(motion, "down") == 0)
        *y = y0 + step * frame;
    else if (strcmp(motion, "up") == 0)
        *y = y0 - step * frame;
}

static int surface_mem(GstBuffer *buffer)
{
    NvBufSurface *surface = NULL;
    GstMapInfo map = GST_MAP_INFO_INIT;
    int mapped = 0;
    int mem = -1;

    if (!buffer)
        return -1;
    surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buffer),
                                        g_quark_from_static_string("nvbufsurface"));
    if (!surface && gst_buffer_map(buffer, &map, GST_MAP_READ)) {
        mapped = 1;
        if (map.size >= sizeof(NvBufSurface))
            surface = (NvBufSurface *)map.data;
    }
    if (surface)
        mem = (int)surface->memType;
    if (mapped)
        gst_buffer_unmap(buffer, &map);
    return mem;
}

static const DsDirectionOutput *direction_of(NvDsObjectMeta *obj)
{
    NvDsMetaList *item;
    static const char *glyphs[] = {"⇐", "⇓", "⇒", "⇑", NULL};

    if (!obj)
        return NULL;
    for (item = obj->obj_user_meta_list; item != NULL; item = item->next) {
        NvDsUserMeta *user = (NvDsUserMeta *)item->data;
        const DsDirectionOutput *out;
        int i;
        if (!user || !user->user_meta_data)
            continue;
        out = (const DsDirectionOutput *)user->user_meta_data;
        for (i = 0; glyphs[i]; i++) {
            if (strcmp(out->object.direction, glyphs[i]) == 0)
                return out;
        }
    }
    return NULL;
}

static GstPadProbeReturn on_direction(GstPad *pad, GstPadProbeInfo *info, gpointer unused)
{
    GstBuffer *buf;
    NvDsBatchMeta *batch;
    NvDsMetaList *frames;

    (void)pad;
    (void)unused;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (frames = batch->frame_meta_list; frames != NULL; frames = frames->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)frames->data;
        NvDsMetaList *objects;
        if (!frame)
            continue;
        for (objects = frame->obj_meta_list; objects != NULL; objects = objects->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)objects->data;
            const DsDirectionOutput *out;
            const char *glyph;
            const char *text;
            if (!obj)
                continue;
            out = direction_of(obj);
            glyph = out ? out->object.direction : "";
            text = obj->text_params.display_text ? obj->text_params.display_text : "";
            g_mutex_lock(&trace_mu);
            fprintf(stderr,
                    "DIRECTION frame=%d left=%.2f top=%.2f width=%.2f height=%.2f "
                    "glyph=%s flowx=%.3f flowy=%.3f text=%s\n",
                    frame->frame_num, obj->rect_params.left, obj->rect_params.top,
                    obj->rect_params.width, obj->rect_params.height, glyph,
                    out ? out->object.flowx : 0.f, out ? out->object.flowy : 0.f, text);
            fflush(stderr);
            g_mutex_unlock(&trace_mu);
        }
    }
    return GST_PAD_PROBE_OK;
}

static int hit_pixel(const char *motion, int r, int g, int b)
{
    if (!motion)
        return 0;
    /* Equality is the color wheel at 90 degrees: green is exactly twice red. */
    if (strcmp(motion, "right") == 0)
        return r >= 40 && r >= 2 * g && r >= 2 * b;
    if (strcmp(motion, "left") == 0)
        return g >= 40 && b >= 40 && r <= 20;
    if (strcmp(motion, "up") == 0)
        return g >= 40 && g >= 2 * r && g >= 2 * b;
    if (strcmp(motion, "down") == 0)
        return b >= 40 && b >= 2 * g && b >= r;
    return 0;
}

static void band_rect(const char *motion, int ox, int oy, int box, int w, int h, int *x0, int *y0,
                      int *x1, int *y1)
{
    int lead0, lead1;
    if (strcmp(motion, "left") == 0) {
        lead0 = ox - 8;
        lead1 = ox + 16;
    }
    else if (strcmp(motion, "down") == 0) {
        lead0 = oy + box - 16;
        lead1 = oy + box + 8;
    }
    else if (strcmp(motion, "up") == 0) {
        lead0 = oy - 8;
        lead1 = oy + 16;
    }
    else {
        lead0 = ox + box - 16;
        lead1 = ox + box + 8;
    }
    if (strcmp(motion, "down") == 0 || strcmp(motion, "up") == 0) {
        *x0 = ox + 8;
        *x1 = ox + box - 8;
        *y0 = lead0;
        *y1 = lead1;
    }
    else {
        *x0 = lead0;
        *x1 = lead1;
        *y0 = oy + 8;
        *y1 = oy + box - 8;
    }
    if (*x0 < 0)
        *x0 = 0;
    if (*y0 < 0)
        *y0 = 0;
    if (*x1 > w)
        *x1 = w;
    if (*y1 > h)
        *y1 = h;
}

/* nvofvisual under memory:NVMM hands out NvBufSurface descriptor buffers
 * (one RGBA slot per batch frame); under raw caps the buffer holds pixels. */
static NvBufSurface *descriptor_surface(GstBuffer *buf)
{
    NvBufSurface *surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                                      g_quark_from_static_string("nvbufsurface"));
    GstMapInfo map = GST_MAP_INFO_INIT;
    if (surface || gst_buffer_get_size(buf) != sizeof(NvBufSurface) ||
        !gst_buffer_map(buf, &map, GST_MAP_READ))
        return surface;
    surface = (NvBufSurface *)map.data;
    gst_buffer_unmap(buf, &map);
    return surface;
}

static void report_visual(GstBuffer *buf, const guint8 *pixels, int w, int h, int stride)
{
    NvDsBatchMeta *batch;
    const char *motion;
    int ox, oy, box, x0, y0, x1, y1, x, y;
    int hit = 0, band_n = 0, max_r = 0, max_g = 0, max_b = 0;
    int bg_r = 0, bg_g = 0, bg_b = 0, bg_n = 0;
    int frame_num = -1;

    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (batch && batch->frame_meta_list && batch->frame_meta_list->data)
        frame_num = ((NvDsFrameMeta *)batch->frame_meta_list->data)->frame_num;
    motion = g_getenv("FLOW_ANOMALY_MOTION");
    box = env_int("FLOW_ANOMALY_BOX");
    object_at(frame_num < 0 ? 0 : frame_num, &ox, &oy);
    if (!motion || box <= 0) {
        fprintf(stderr, "VISUAL_MAP_FAIL frame=%d reason=env\n", frame_num);
        return;
    }
    band_rect(motion, ox, oy, box, w, h, &x0, &y0, &x1, &y1);
    for (y = y0; y < y1; y++) {
        const guint8 *row = pixels + y * stride;
        for (x = x0; x < x1; x++) {
            int r = row[x * 4 + 0];
            int g = row[x * 4 + 1];
            int b = row[x * 4 + 2];
            band_n++;
            if (r > max_r)
                max_r = r;
            if (g > max_g)
                max_g = g;
            if (b > max_b)
                max_b = b;
            if (hit_pixel(motion, r, g, b))
                hit++;
        }
    }
    for (y = 8; y < 24 && y < h; y++) {
        const guint8 *row = pixels + y * stride;
        for (x = 8; x < 24 && x < w; x++) {
            bg_r += row[x * 4 + 0];
            bg_g += row[x * 4 + 1];
            bg_b += row[x * 4 + 2];
            bg_n++;
        }
    }
    g_mutex_lock(&trace_mu);
    fprintf(stderr,
            "VISUAL frame=%d w=%d h=%d hit=%d band_n=%d max_r=%d max_g=%d max_b=%d "
            "bg_r=%d bg_g=%d bg_b=%d bg_n=%d\n",
            frame_num, w, h, hit, band_n, max_r, max_g, max_b,
            bg_n ? bg_r / bg_n : 999, bg_n ? bg_g / bg_n : 999, bg_n ? bg_b / bg_n : 999, bg_n);
    fflush(stderr);
    g_mutex_unlock(&trace_mu);
}

static GstPadProbeReturn on_visual(GstPad *pad, GstPadProbeInfo *info, gpointer unused)
{
    GstBuffer *buf;
    GstCaps *caps;
    GstVideoInfo vinfo;
    GstVideoFrame frame;
    NvBufSurface *surface;
    GstBuffer *copy = NULL;

    (void)unused;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    caps = gst_pad_get_current_caps(pad);
    if (!caps || !gst_video_info_from_caps(&vinfo, caps)) {
        if (caps)
            gst_caps_unref(caps);
        fprintf(stderr, "VISUAL_MAP_FAIL frame=-1 reason=caps\n");
        return GST_PAD_PROBE_OK;
    }
    gst_caps_unref(caps);
    surface = descriptor_surface(buf);
    if (surface) {
        NvBufSurfaceParams *sp;
        if (!surface->surfaceList || surface->numFilled < 1 ||
            surface->surfaceList[0].colorFormat != NVBUF_COLOR_FORMAT_RGBA ||
            NvBufSurfaceMap(surface, 0, 0, NVBUF_MAP_READ) != 0) {
            fprintf(stderr, "VISUAL_MAP_FAIL frame=-1 reason=surface\n");
            fflush(stderr);
            return GST_PAD_PROBE_OK;
        }
        NvBufSurfaceSyncForCpu(surface, 0, 0);
        sp = &surface->surfaceList[0];
        report_visual(buf, (const guint8 *)sp->mappedAddr.addr[0], (int)sp->width, (int)sp->height,
                      (int)sp->planeParams.pitch[0]);
        NvBufSurfaceUnMap(surface, 0, 0);
        return GST_PAD_PROBE_OK;
    }
    copy = gst_buffer_copy_deep(buf);
    if (!copy)
        copy = gst_buffer_ref(buf);
    if (!gst_video_frame_map(&frame, &vinfo, copy, GST_MAP_READ)) {
        fprintf(stderr, "VISUAL_MAP_FAIL frame=-1 reason=map\n");
        fflush(stderr);
        gst_buffer_unref(copy);
        return GST_PAD_PROBE_OK;
    }
    report_visual(buf, (const guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&frame, 0),
                  GST_VIDEO_FRAME_WIDTH(&frame), GST_VIDEO_FRAME_HEIGHT(&frame),
                  GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0));
    gst_video_frame_unmap(&frame);
    gst_buffer_unref(copy);
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn on_nvof(GstPad *pad, GstPadProbeInfo *info, gpointer unused)
{
    GstBuffer *buf;
    NvDsBatchMeta *batch;
    int frame_num = -1;
    int mem;

    (void)pad;
    (void)unused;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    mem = surface_mem(buf);
    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (batch && batch->frame_meta_list && batch->frame_meta_list->data)
        frame_num = ((NvDsFrameMeta *)batch->frame_meta_list->data)->frame_num;
    g_mutex_lock(&trace_mu);
    fprintf(stderr, "NVOF frame=%d mem=%d\n", frame_num, mem);
    fflush(stderr);
    g_mutex_unlock(&trace_mu);
    return GST_PAD_PROBE_OK;
}

static void attach(GstElement *elem, GstPadProbeCallback callback)
{
    GstPad *pad = gst_element_get_static_pad(elem, "src");
    if (!pad)
        return;
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, callback, NULL, NULL);
    gst_object_unref(pad);
}

GstElement *__wrap_gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    GstElement *elem = __real_gst_element_factory_make(factoryname, name);
    if (!elem || !name)
        return elem;
    if (g_strcmp0(name, "dsdirection") == 0)
        attach(elem, on_direction);
    else if (g_strcmp0(name, "nvopticalflowvisual") == 0)
        attach(elem, on_visual);
    else if (g_strcmp0(name, "nvopticalflow") == 0)
        attach(elem, on_nvof);
    return elem;
}
