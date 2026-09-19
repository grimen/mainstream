/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvstreamdemux — split an nvstreammux batch by pad_index / source-id.
 * v1: host NvBufSurface copy; CUDA shared-mem wrap deferred.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvstreamdemux.h"
#include "mux_blit.h"

#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

#include <gst/video/video.h>
#include <stdio.h>
#include <string.h>

#define FORMATS "NV12, RGBA, I420"

GST_DEBUG_CATEGORY_STATIC(gst_nvstreamdemux_debug);
#define GST_CAT_DEFAULT gst_nvstreamdemux_debug

struct _GstNvStreamDemux {
    GstElement parent;
    GstPad *sinkpad;
    GMutex lock;
    GHashTable *srcpads; /* guint pad_index -> GstPad* */
    GstCaps *sink_caps;
    GstVideoInfo sink_info;
    gboolean have_info;
};

G_DEFINE_TYPE(GstNvStreamDemux, gst_nvstreamdemux, GST_TYPE_ELEMENT);

static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

static GstStaticPadTemplate src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src_%u", GST_PAD_SRC, GST_PAD_REQUEST,
    GST_STATIC_CAPS("video/x-raw, format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]; "
                    "video/x-raw(memory:NVMM), format=(string){ " FORMATS " }, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "
                    "framerate=(fraction)[ 0/1, MAX ]"));

static void nvbuf_gst_free(gpointer p)
{
    NvBufSurfaceDestroy((NvBufSurface *)p);
}

static GstPad *lookup_src(GstNvStreamDemux *demux, guint index)
{
    return g_hash_table_lookup(demux->srcpads, GUINT_TO_POINTER(index));
}

static GstBuffer *split_frame(GstNvStreamDemux *demux, GstBuffer *in, NvBufSurface *src_surf,
                              NvDsBatchMeta *src_batch, guint index)
{
    NvDsFrameMeta *src_fm = nvds_get_nth_frame_meta(src_batch->frame_meta_list, index);
    if (!src_fm)
        return NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    if (src_surf && index < src_surf->batchSize) {
        NvBufSurfaceParams *sp = &src_surf->surfaceList[index];
        p.width = sp->width;
        p.height = sp->height;
        p.colorFormat = sp->colorFormat;
    }
    else if (demux->have_info) {
        p.width = (guint)demux->sink_info.width;
        p.height = (guint)demux->sink_info.height;
        if (!gst_nv_mux_format_to_nvbuf(demux->sink_info.finfo->format, &p.colorFormat))
            p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    }
    else {
        p.width = 16;
        p.height = 16;
        p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    }
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *dst = NULL;
    if (NvBufSurfaceCreate(&dst, 1, &p) != 0)
        return NULL;
    dst->numFilled = 1;
    if (src_surf && index < src_surf->batchSize) {
        if (NvBufSurfaceMap(src_surf, (int)index, -1, NVBUF_MAP_READ) == 0 &&
            NvBufSurfaceMap(dst, 0, -1, NVBUF_MAP_WRITE) == 0) {
            NvBufSurfaceParams *a = &src_surf->surfaceList[index];
            NvBufSurfaceParams *b = &dst->surfaceList[0];
            guint n = a->planeParams.num_planes < b->planeParams.num_planes
                          ? a->planeParams.num_planes
                          : b->planeParams.num_planes;
            for (guint pl = 0; pl < n; pl++) {
                guint rows = a->planeParams.height[pl] < b->planeParams.height[pl]
                                 ? a->planeParams.height[pl]
                                 : b->planeParams.height[pl];
                guint bytes = a->planeParams.width[pl] * a->planeParams.bytesPerPix[pl];
                if (bytes > b->planeParams.pitch[pl])
                    bytes = b->planeParams.pitch[pl];
                for (guint y = 0; y < rows; y++)
                    memcpy((guint8 *)b->mappedAddr.addr[pl] + y * b->planeParams.pitch[pl],
                           (guint8 *)a->mappedAddr.addr[pl] + y * a->planeParams.pitch[pl], bytes);
            }
            NvBufSurfaceUnMap(dst, 0, -1);
            NvBufSurfaceUnMap(src_surf, (int)index, -1);
        }
    }
    GstBuffer *out = gst_buffer_new_wrapped_full(0, dst, sizeof(NvBufSurface), 0,
                                                 sizeof(NvBufSurface), dst, nvbuf_gst_free);
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    nvds_copy_frame_meta(src_fm, fm);
    fm->batch_id = 0;
    nvds_add_frame_meta_to_batch(batch, fm);
    NvDsMeta *meta = gst_buffer_add_nvds_meta(out, batch, NULL, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    if (meta) {
        meta->meta_type = NVDS_BATCH_GST_META;
        batch->base_meta.batch_meta = batch;
        batch->base_meta.copy_func = nvds_batch_meta_copy_func;
        batch->base_meta.release_func = nvds_batch_meta_release_func;
    }
    GST_BUFFER_PTS(out) = src_fm->buf_pts;
    if (GST_BUFFER_PTS_IS_VALID(in))
        GST_BUFFER_PTS(out) = GST_BUFFER_PTS(in);
    return out;
}

static GstFlowReturn gst_nvstreamdemux_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    GstNvStreamDemux *demux = GST_NVSTREAMDEMUX(parent);
    (void)pad;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch) {
        GST_ERROR_OBJECT(demux, "NvDsBatchMeta not found for input buffer");
        gst_buffer_unref(buf);
        return GST_FLOW_ERROR;
    }
    NvBufSurface *surf = NULL;
    GstMapInfo map = GST_MAP_INFO_INIT;
    if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
        if (map.size >= sizeof(NvBufSurface))
            surf = (NvBufSurface *)map.data;
    }
    GstFlowReturn ret = GST_FLOW_OK;
    for (guint i = 0; i < batch->num_frames_in_batch; i++) {
        NvDsFrameMeta *fm = nvds_get_nth_frame_meta(batch->frame_meta_list, i);
        if (!fm)
            continue;
        g_mutex_lock(&demux->lock);
        GstPad *src = lookup_src(demux, fm->pad_index);
        g_mutex_unlock(&demux->lock);
        if (!src || !gst_pad_is_linked(src))
            continue;
        GstBuffer *out = split_frame(demux, buf, surf, batch, i);
        if (!out) {
            ret = GST_FLOW_ERROR;
            break;
        }
        GstFlowReturn r = gst_pad_push(src, out);
        if (r == GST_FLOW_NOT_LINKED)
            r = GST_FLOW_OK;
        if (r != GST_FLOW_OK) {
            ret = r;
            break;
        }
    }
    if (map.memory)
        gst_buffer_unmap(buf, &map);
    gst_buffer_unref(buf);
    return ret;
}

static gboolean gst_nvstreamdemux_sink_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    GstNvStreamDemux *demux = GST_NVSTREAMDEMUX(parent);
    switch (GST_EVENT_TYPE(event)) {
        case GST_EVENT_CAPS: {
            GstCaps *caps = NULL;
            gst_event_parse_caps(event, &caps);
            gst_caps_replace(&demux->sink_caps, caps);
            demux->have_info = gst_video_info_from_caps(&demux->sink_info, caps);
            GHashTableIter iter;
            gpointer key = NULL, val = NULL;
            g_hash_table_iter_init(&iter, demux->srcpads);
            while (g_hash_table_iter_next(&iter, &key, &val)) {
                GstPad *src = val;
                GstCaps *c = gst_caps_copy(caps);
                (void)key;
                gst_pad_set_caps(src, c);
                gst_pad_push_event(src, gst_event_new_caps(c));
                gst_caps_unref(c);
            }
            gst_event_unref(event);
            return TRUE;
        }
        case GST_EVENT_STREAM_START:
        case GST_EVENT_SEGMENT:
        case GST_EVENT_EOS:
        case GST_EVENT_FLUSH_START:
        case GST_EVENT_FLUSH_STOP: {
            GHashTableIter iter;
            gpointer key = NULL, val = NULL;
            g_hash_table_iter_init(&iter, demux->srcpads);
            gboolean first = TRUE;
            while (g_hash_table_iter_next(&iter, &key, &val)) {
                (void)key;
                GstPad *src = val;
                if (first) {
                    gst_pad_push_event(src, event);
                    first = FALSE;
                }
                else
                    gst_pad_push_event(src, gst_event_ref(event));
            }
            if (first)
                gst_event_unref(event);
            return TRUE;
        }
        default:
            return gst_pad_event_default(pad, parent, event);
    }
}

static GstPad *gst_nvstreamdemux_request_new_pad(GstElement *element, GstPadTemplate *templ,
                                                 const gchar *name, const GstCaps *caps)
{
    GstNvStreamDemux *demux = GST_NVSTREAMDEMUX(element);
    guint index = 0;
    (void)caps;
    if (!name || sscanf(name, "src_%u", &index) != 1) {
        GST_ERROR_OBJECT(element, "Pad should be named 'src_%%u'");
        return NULL;
    }
    g_mutex_lock(&demux->lock);
    if (g_hash_table_contains(demux->srcpads, GUINT_TO_POINTER(index))) {
        g_mutex_unlock(&demux->lock);
        GST_ERROR_OBJECT(element, "Pad named '%s' already requested", name);
        return NULL;
    }
    GstPad *pad = gst_pad_new_from_template(templ, name);
    gst_pad_use_fixed_caps(pad);
    gst_pad_set_active(pad, TRUE);
    g_hash_table_insert(demux->srcpads, GUINT_TO_POINTER(index), pad);
    gst_element_add_pad(element, pad);
    g_mutex_unlock(&demux->lock);
    return pad;
}

static void gst_nvstreamdemux_release_pad(GstElement *element, GstPad *pad)
{
    GstNvStreamDemux *demux = GST_NVSTREAMDEMUX(element);
    guint index = 0;
    const gchar *name = GST_PAD_NAME(pad);
    if (!name || sscanf(name, "src_%u", &index) != 1)
        return;
    g_mutex_lock(&demux->lock);
    g_hash_table_remove(demux->srcpads, GUINT_TO_POINTER(index));
    gst_pad_set_active(pad, FALSE);
    gst_element_remove_pad(element, pad);
    g_mutex_unlock(&demux->lock);
}

static void gst_nvstreamdemux_finalize(GObject *obj)
{
    GstNvStreamDemux *demux = GST_NVSTREAMDEMUX(obj);
    g_hash_table_destroy(demux->srcpads);
    gst_caps_replace(&demux->sink_caps, NULL);
    g_mutex_clear(&demux->lock);
    G_OBJECT_CLASS(gst_nvstreamdemux_parent_class)->finalize(obj);
}

static void gst_nvstreamdemux_class_init(GstNvStreamDemuxClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvstreamdemux_debug, "nvstreamdemux", 0, "nvstreamdemux");

    gobject_class->finalize = gst_nvstreamdemux_finalize;
    gst_element_class_set_static_metadata(element_class, "Stream demultiplexer", "Generic",
                                          "1-to-N pipe stream demultiplexing",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);
    element_class->request_new_pad = GST_DEBUG_FUNCPTR(gst_nvstreamdemux_request_new_pad);
    element_class->release_pad = GST_DEBUG_FUNCPTR(gst_nvstreamdemux_release_pad);
}

static void gst_nvstreamdemux_init(GstNvStreamDemux *demux)
{
    g_mutex_init(&demux->lock);
    demux->srcpads = g_hash_table_new(NULL, NULL);
    gst_video_info_init(&demux->sink_info);
    demux->sinkpad = gst_pad_new_from_static_template(&sink_tmpl, "sink");
    gst_pad_set_chain_function(demux->sinkpad, GST_DEBUG_FUNCPTR(gst_nvstreamdemux_chain));
    gst_pad_set_event_function(demux->sinkpad, GST_DEBUG_FUNCPTR(gst_nvstreamdemux_sink_event));
    gst_element_add_pad(GST_ELEMENT(demux), demux->sinkpad);
}

gboolean gst_nvstreamdemux_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvstreamdemux", GST_RANK_PRIMARY, GST_TYPE_NVSTREAMDEMUX);
}
