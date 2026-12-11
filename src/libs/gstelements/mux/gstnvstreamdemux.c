/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvstreamdemux: split an nvstreammux batch onto src_%u by pad_index (video) or by
 * NvBufAudio sourceId (audio).
 *
 * Behaviour contract: Apache-2.0 gst-nvmultistream2/gstnvstreamdemux.cpp (DS 9.1), plus
 * the open headers nvbufaudio.h, gst-nvevent.h (event type ids only), gstnvdsmeta.h and
 * nvds_latency_meta.h. Divergences are listed in PORTING-NOTES.md ("nvstreamdemux").
 * Video: host NvBufSurface copy per output. A shallow surfaceList view like the fork's
 * is not safe with our surface lib, so it is not used here.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvstreamdemux.h"
#include "mux_blit.h"

#include "gst-nvevent.h"
#include "gstnvdsmeta.h"
#include "nvbufaudio.h"
#include "nvbufsurface.h"
#include "nvds_latency_meta.h"

#include <gst/video/video.h>
#include <stdio.h>
#include <string.h>

#define VIDEO_FORMATS "NV12, RGBA, I420"
#define VIDEO_FIELDS                                                                               \
    "format=(string){ " VIDEO_FORMATS " }, width=(int)[ 1, MAX ], height=(int)[ 1, MAX ], "        \
    "framerate=(fraction)[ 0/1, MAX ]"
#define AUDIO_FIELDS                                                                               \
    "format=(string){ S16LE, F32LE }, layout=(string)interleaved, "                                \
    "channels=(int)[ 1, MAX ], rate=(int)[ 1, MAX ]"

GST_DEBUG_CATEGORY_STATIC(gst_nvstreamdemux_debug);
#define GST_CAT_DEFAULT gst_nvstreamdemux_debug

struct _GstNvStreamDemux {
    GstElement parent;
    GstPad *sinkpad;
    GMutex lock;
    GHashTable *srcpads;  /* guint index -> GstPad* (owned by the element) */
    GHashTable *pad_caps; /* guint index -> GstCaps* from GST_NVEVENT_UPDATE_CAPS */
    GHashTable *eos_flag; /* guint index -> 1 once EOS went out on that pad */
    GstCaps *sink_caps;
    GstVideoInfo sink_info;
    gboolean have_info;
    gboolean is_audio;
    guint num_surfaces_per_frame;
    GstSegment segment;
    gboolean have_segment;
};

G_DEFINE_TYPE(GstNvStreamDemux, gst_nvstreamdemux, GST_TYPE_ELEMENT);

/* Fork sink: video NVMM + audio/x-raw(memory:NVMM) (NvBufAudio). System-memory video
 * stays accepted because our nvstreammux negotiates plain video/x-raw on CPU boxes. */
static GstStaticPadTemplate sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/x-raw, " VIDEO_FIELDS "; "
                                            "video/x-raw(memory:NVMM), " VIDEO_FIELDS "; "
                                            "audio/x-raw(memory:NVMM), " AUDIO_FIELDS));

static GstStaticPadTemplate src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src_%u", GST_PAD_SRC, GST_PAD_REQUEST,
                            GST_STATIC_CAPS("video/x-raw, " VIDEO_FIELDS "; "
                                            "video/x-raw(memory:NVMM), " VIDEO_FIELDS "; "
                                            "audio/x-raw, " AUDIO_FIELDS));

typedef struct {
    GstPad *pad;
    guint index;
} SrcRef;

static GstPad *lookup_src_ref(GstNvStreamDemux *demux, guint index)
{
    g_mutex_lock(&demux->lock);
    GstPad *pad = g_hash_table_lookup(demux->srcpads, GUINT_TO_POINTER(index));
    if (pad)
        gst_object_ref(pad);
    g_mutex_unlock(&demux->lock);
    return pad;
}

/* Referenced copy of all src pads, so events are pushed without holding the lock. */
static GArray *snapshot_srcpads(GstNvStreamDemux *demux)
{
    GArray *arr = g_array_new(FALSE, FALSE, sizeof(SrcRef));
    GHashTableIter it;
    gpointer key = NULL, val = NULL;
    g_mutex_lock(&demux->lock);
    g_hash_table_iter_init(&it, demux->srcpads);
    while (g_hash_table_iter_next(&it, &key, &val)) {
        SrcRef r = {gst_object_ref(GST_PAD(val)), GPOINTER_TO_UINT(key)};
        g_array_append_val(arr, r);
    }
    g_mutex_unlock(&demux->lock);
    return arr;
}

static void snapshot_free(GArray *arr)
{
    for (guint i = 0; i < arr->len; i++)
        gst_object_unref(g_array_index(arr, SrcRef, i).pad);
    g_array_free(arr, TRUE);
}

static gboolean caps_is_video(const GstCaps *caps)
{
    const GstStructure *s =
        caps && gst_caps_get_size(caps) > 0 ? gst_caps_get_structure(caps, 0) : NULL;
    return s && gst_structure_has_name(s, "video/x-raw");
}

/* Fork set_src_pad_caps: audio src caps are the sink caps without memory:NVMM.
 * Call with demux->lock held. */
static GstCaps *derive_src_caps(GstNvStreamDemux *demux)
{
    if (!demux->sink_caps)
        return NULL;
    GstCaps *caps = gst_caps_copy(demux->sink_caps);
    if (demux->is_audio) {
        for (guint i = 0; i < gst_caps_get_size(caps); i++) {
            GstCapsFeatures *ft = gst_caps_get_features(caps, i);
            if (ft && gst_caps_features_contains(ft, "memory:NVMM"))
                gst_caps_features_remove(ft, "memory:NVMM");
        }
    }
    return caps;
}

static GstCaps *caps_for_index(GstNvStreamDemux *demux, guint index)
{
    GstCaps *caps = NULL;
    g_mutex_lock(&demux->lock);
    caps = g_hash_table_lookup(demux->pad_caps, GUINT_TO_POINTER(index));
    if (caps)
        gst_caps_ref(caps);
    else
        caps = derive_src_caps(demux);
    g_mutex_unlock(&demux->lock);
    return caps;
}

static gboolean pad_has_sticky(GstPad *pad, GstEventType type)
{
    GstEvent *ev = gst_pad_get_sticky_event(pad, type, 0);
    if (!ev)
        return FALSE;
    gst_event_unref(ev);
    return TRUE;
}

/* Fork send_stream_start_if_not_already_sent: one STREAM_START per src pad, the source's
 * stream-id when update-caps carries one, else "unique-stream-id-<index>". */
static void send_stream_start_once(GstPad *src, guint index, const gchar *stream_id)
{
    if (pad_has_sticky(src, GST_EVENT_STREAM_START))
        return;
    gchar *id = stream_id ? g_strdup(stream_id) : g_strdup_printf("unique-stream-id-%u", index);
    gst_pad_push_event(src, gst_event_new_stream_start(id));
    g_free(id);
}

/* Bring a pad up to stream-start -> caps (-> segment) before data or EOS goes out on it.
 * The fork only does this on CAPS / UPDATE_CAPS. We also do it lazily, because our mux
 * sends no per-stream events and pads may be requested mid-stream. */
static void pad_setup(GstNvStreamDemux *demux, GstPad *src, guint index, gboolean with_segment)
{
    send_stream_start_once(src, index, NULL);
    if (!gst_pad_has_current_caps(src)) {
        GstCaps *caps = caps_for_index(demux, index);
        if (caps) {
            gst_pad_push_event(src, gst_event_new_caps(caps));
            gst_caps_unref(caps);
        }
    }
    if (with_segment && demux->have_segment && gst_pad_has_current_caps(src) &&
        !pad_has_sticky(src, GST_EVENT_SEGMENT))
        gst_pad_push_event(src, gst_event_new_segment(&demux->segment));
}

/* Fork move_gst_meta: GstMetas that nvstreammux parked on the frame as
 * NVDS_BUFFER_GST_AS_FRAME_USER_META go back onto the output buffer, and the user meta
 * is dropped. A carried GstVideoMeta is skipped when the output already describes its
 * own layout (host wrap). */
static void move_gst_metas(GstBuffer *out, NvDsFrameMeta *fm)
{
    for (;;) {
        NvDsUserMeta *hit = NULL;
        for (GList *l = fm->frame_user_meta_list; l; l = l->next) {
            NvDsUserMeta *um = l->data;
            if (um && um->base_meta.meta_type == (NvDsMetaType)NVDS_BUFFER_GST_AS_FRAME_USER_META) {
                hit = um;
                break;
            }
        }
        if (!hit)
            return;
        GstBuffer *mb = hit->user_meta_data;
        if (mb && GST_IS_BUFFER(mb)) {
            gpointer state = NULL;
            GstMeta *gm;
            gboolean out_has_vmeta = gst_buffer_get_video_meta(out) != NULL;
            while ((gm = gst_buffer_iterate_meta(mb, &state)) != NULL) {
                if (!gm->info || !gm->info->transform_func)
                    continue;
                if (out_has_vmeta && gm->info->api == GST_VIDEO_META_API_TYPE)
                    continue;
                GstMetaTransformCopy copy_data = {FALSE, 0, (gsize)-1};
                gm->info->transform_func(out, gm, mb, _gst_meta_transform_copy, &copy_data);
            }
        }
        nvds_remove_user_meta_from_frame(fm, hit);
    }
}

/* Fork create_shared_mem_buf: batch-level latency metas for (stream, frame_num) follow
 * the frame, copied with copy_func(user_meta, NULL). */
static void copy_latency_metas(NvDsBatchMeta *src_batch, NvDsBatchMeta *dst_batch, guint stream,
                               guint frame_num)
{
    for (GList *l = src_batch->batch_user_meta_list; l; l = l->next) {
        NvDsUserMeta *um = l->data;
        if (!um || um->base_meta.meta_type != NVDS_LATENCY_MEASUREMENT_META)
            continue;
        NvDsMetaCompLatency *lat = um->user_meta_data;
        if (!lat || lat->source_id != stream || lat->frame_num != frame_num)
            continue;
        if (!um->base_meta.copy_func)
            continue;
        NvDsUserMeta *d = nvds_acquire_user_meta_from_pool(dst_batch);
        if (!d)
            continue;
        d->base_meta.meta_type = um->base_meta.meta_type;
        d->base_meta.copy_func = um->base_meta.copy_func;
        d->base_meta.release_func = um->base_meta.release_func;
        d->base_meta.uContext = um->base_meta.uContext;
        d->user_meta_data = um->base_meta.copy_func(um, NULL);
        nvds_add_user_meta_to_batch(dst_batch, d);
    }
}

static void copy_slot(NvBufSurface *src, guint si, NvBufSurface *dst, guint di)
{
    if (NvBufSurfaceMap(src, (int)si, -1, NVBUF_MAP_READ) != 0)
        return;
    if (NvBufSurfaceMap(dst, (int)di, -1, NVBUF_MAP_WRITE) != 0) {
        NvBufSurfaceUnMap(src, (int)si, -1);
        return;
    }
    NvBufSurfaceParams *a = &src->surfaceList[si];
    NvBufSurfaceParams *b = &dst->surfaceList[di];
    guint n = MIN(a->planeParams.num_planes, b->planeParams.num_planes);
    for (guint pl = 0; pl < n; pl++) {
        guint rows = MIN(a->planeParams.height[pl], b->planeParams.height[pl]);
        guint bytes = a->planeParams.width[pl] * a->planeParams.bytesPerPix[pl];
        bytes = MIN(bytes, b->planeParams.pitch[pl]);
        for (guint y = 0; y < rows; y++)
            memcpy((guint8 *)b->mappedAddr.addr[pl] + y * b->planeParams.pitch[pl],
                   (guint8 *)a->mappedAddr.addr[pl] + y * a->planeParams.pitch[pl], bytes);
    }
    NvBufSurfaceUnMap(dst, (int)di, -1);
    NvBufSurfaceUnMap(src, (int)si, -1);
}

/* One output for frames [first, first + n): n surfaces (num-surfaces-per-frame) + their
 * frame metas (batch_id 0..n-1). */
static GstBuffer *split_frames(GstNvStreamDemux *demux, NvBufSurface *src_surf,
                               NvDsBatchMeta *src_batch, guint first, guint n)
{
    NvDsFrameMeta *first_fm = nvds_get_nth_frame_meta(src_batch->frame_meta_list, first);
    if (!first_fm)
        return NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    if (src_surf && first < src_surf->batchSize) {
        NvBufSurfaceParams *sp = &src_surf->surfaceList[first];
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
    if (NvBufSurfaceCreate(&dst, n, &p) != 0)
        return NULL;
    dst->numFilled = n;
    for (guint k = 0; k < n; k++)
        if (src_surf && first + k < src_surf->batchSize)
            copy_slot(src_surf, first + k, dst, k);

    GstVideoFormat fmt = GST_VIDEO_FORMAT_NV12;
    if (demux->have_info && demux->sink_info.finfo)
        fmt = demux->sink_info.finfo->format;
    GstBuffer *out = gst_nv_wrap_surface_as_video(dst, fmt);
    if (!out)
        return NULL; /* the wrap destroyed dst */

    NvDsBatchMeta *batch = nvds_create_batch_meta(n);
    NvDsMeta *meta = gst_buffer_add_nvds_meta(out, batch, NULL, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    if (meta) {
        meta->meta_type = NVDS_BATCH_GST_META;
        batch->base_meta.batch_meta = batch;
        batch->base_meta.copy_func = nvds_batch_meta_copy_func;
        batch->base_meta.release_func = nvds_batch_meta_release_func;
    }
    batch->max_frames_in_batch = n;
    guint frame_number = 0;
    for (guint k = 0; k < n; k++) {
        NvDsFrameMeta *src_fm = nvds_get_nth_frame_meta(src_batch->frame_meta_list, first + k);
        if (!src_fm)
            break;
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
        nvds_copy_frame_meta(src_fm, fm);
        fm->batch_id = k;
        nvds_add_frame_meta_to_batch(batch, fm);
        move_gst_metas(out, fm);
        /* fork: one latency meta covers all surfaces of a frame (dewarper case) */
        if (frame_number == 0)
            frame_number = (guint)src_fm->frame_num;
    }
    copy_latency_metas(src_batch, batch, first_fm->pad_index, frame_number);
    GST_BUFFER_PTS(out) = first_fm->buf_pts;
    return out;
}

/* Fork sink_chain_audio_batch: each NvBufAudio entry becomes one zero-copy buffer on
 * src_<sourceId>. The buffer holds a ref on the batch. */
static GstFlowReturn chain_audio(GstNvStreamDemux *demux, GstBuffer *buf)
{
    GstMapInfo map = GST_MAP_INFO_INIT;
    NvBufAudio *ab = NULL;
    if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
        if (map.size >= sizeof(NvBufAudio))
            ab = (NvBufAudio *)map.data;
        gst_buffer_unmap(buf, &map);
    }
    if (!ab || (ab->numFilled && !ab->audioBuffers)) {
        GST_ERROR_OBJECT(demux, "audio batch is not an NvBufAudio");
        gst_buffer_unref(buf);
        return GST_FLOW_ERROR;
    }
    guint n = 0;
    GstPad **pads = g_new0(GstPad *, ab->numFilled + 1);
    GstBuffer **outs = g_new0(GstBuffer *, ab->numFilled + 1);
    for (guint i = 0; i < ab->numFilled; i++) {
        NvBufAudioParams *pa = &ab->audioBuffers[i];
        GstPad *src = lookup_src_ref(demux, pa->sourceId);
        if (!src || !gst_pad_is_linked(src) || !pa->dataPtr || pa->dataSize == 0) {
            GST_WARNING_OBJECT(demux, "Pushing of buffer skipped for stream %u", pa->sourceId);
            if (src)
                gst_object_unref(src);
            continue;
        }
        pad_setup(demux, src, pa->sourceId, TRUE);
        outs[n] = gst_buffer_new_wrapped_full(GST_MEMORY_FLAG_READONLY, pa->dataPtr, pa->dataSize,
                                              0, pa->dataSize, gst_buffer_ref(buf),
                                              (GDestroyNotify)gst_buffer_unref);
        GST_BUFFER_PTS(outs[n]) = pa->bufPts;
        GST_BUFFER_DURATION(outs[n]) = pa->duration;
        pads[n++] = src;
    }
    /* fork: split everything first, then push; stop only on GST_FLOW_ERROR */
    GstFlowReturn ret = GST_FLOW_OK;
    for (guint i = 0; i < n; i++) {
        GstBuffer *out = outs[i];
        outs[i] = NULL;
        if (ret == GST_FLOW_ERROR) {
            gst_buffer_unref(out);
        }
        else {
            GstFlowReturn r = gst_pad_push(pads[i], out);
            if (r != GST_FLOW_OK)
                GST_WARNING_OBJECT(demux, "Pushing of audio buffer failed: %s",
                                   gst_flow_get_name(r));
            if (r == GST_FLOW_ERROR)
                ret = r;
        }
        gst_object_unref(pads[i]);
    }
    g_free(pads);
    g_free(outs);
    gst_buffer_unref(buf);
    return ret;
}

static GstFlowReturn gst_nvstreamdemux_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    GstNvStreamDemux *demux = GST_NVSTREAMDEMUX(parent);
    (void)pad;
    if (demux->is_audio)
        return chain_audio(demux, buf);
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch) {
        GST_ERROR_OBJECT(demux, "NvDsBatchMeta not found for input buffer");
        gst_buffer_unref(buf);
        return GST_FLOW_ERROR;
    }
    NvBufSurface *surf = gst_nv_buffer_peek_surface(buf);
    guint nspf = demux->num_surfaces_per_frame ? demux->num_surfaces_per_frame : 1;
    GstFlowReturn ret = GST_FLOW_OK;
    gboolean failed = FALSE;
    GST_LOG_OBJECT(demux, "input batch frames=%u", batch->num_frames_in_batch);
    /* Fork: every stream is pushed; the batch returns the last push's flow. */
    for (guint i = 0; i < batch->num_frames_in_batch; i += nspf) {
        NvDsFrameMeta *fm = nvds_get_nth_frame_meta(batch->frame_meta_list, i);
        if (!fm)
            continue;
        GstPad *src = lookup_src_ref(demux, fm->pad_index);
        GST_LOG_OBJECT(demux, "demux batch frames=%u index=%u pad_index=%u linked=%d caps=%d",
                       batch->num_frames_in_batch, i, fm->pad_index,
                       src ? gst_pad_is_linked(src) : 0, src ? gst_pad_has_current_caps(src) : 0);
        if (!src)
            continue;
        if (!gst_pad_is_linked(src)) {
            gst_object_unref(src);
            continue;
        }
        pad_setup(demux, src, fm->pad_index, TRUE);
        if (!gst_pad_has_current_caps(src)) {
            gst_object_unref(src);
            continue;
        }
        guint n = MIN(nspf, batch->num_frames_in_batch - i);
        GstBuffer *out = split_frames(demux, surf, batch, i, n);
        if (!out) {
            GST_ERROR_OBJECT(demux, "failed to split frame %u for stream %u", i, fm->pad_index);
            failed = TRUE;
            gst_object_unref(src);
            continue;
        }
        GstFlowReturn r = gst_pad_push(src, out);
        gst_object_unref(src);
        if (r == GST_FLOW_NOT_LINKED)
            r = GST_FLOW_OK;
        ret = r;
    }
    gst_buffer_unref(buf);
    return failed ? GST_FLOW_ERROR : ret;
}

static gboolean structure_get_uint_any(const GstStructure *s, const gchar *field, guint *out)
{
    gint v = 0;
    if (gst_structure_get_uint(s, field, out))
        return TRUE;
    if (gst_structure_get_int(s, field, &v) && v >= 0) {
        *out = (guint)v;
        return TRUE;
    }
    return FALSE;
}

/* GST_NVEVENT_UPDATE_CAPS: fields as the fork demux reads them. The fork reads them as
 * uint. gst-nvdsvideotemplate builds width/height as int, so both are accepted. */
static gboolean handle_update_caps(GstNvStreamDemux *demux, GstEvent *event)
{
    const GstStructure *s = gst_event_get_structure(event);
    guint index = 0, w = 0, h = 0;
    gchar *sid = NULL;
    if (s) {
        structure_get_uint_any(s, "stream-id", &index);
        structure_get_uint_any(s, "width-val", &w);
        structure_get_uint_any(s, "height-val", &h);
        sid = g_strdup(gst_structure_get_string(s, "stream-id-str"));
    }
    gst_event_unref(event);
    g_mutex_lock(&demux->lock);
    GstCaps *caps = derive_src_caps(demux);
    if (caps && !demux->is_audio) {
        GstStructure *cs = gst_caps_get_structure(caps, 0);
        if (w > 0 && gst_structure_has_field(cs, "width"))
            gst_structure_set(cs, "width", G_TYPE_INT, (gint)w, NULL);
        if (h > 0 && gst_structure_has_field(cs, "height"))
            gst_structure_set(cs, "height", G_TYPE_INT, (gint)h, NULL);
        if (gst_structure_has_field(cs, "batch-size"))
            gst_structure_set(cs, "batch-size", G_TYPE_UINT, 1u, NULL);
    }
    if (caps)
        g_hash_table_replace(demux->pad_caps, GUINT_TO_POINTER(index), gst_caps_ref(caps));
    g_mutex_unlock(&demux->lock);

    gboolean ret = TRUE;
    GstPad *src = lookup_src_ref(demux, index);
    if (src && caps) {
        send_stream_start_once(src, index, sid);
        ret = gst_pad_push_event(src, gst_event_new_caps(caps));
    }
    if (src)
        gst_object_unref(src);
    if (caps)
        gst_caps_unref(caps);
    g_free(sid);
    return ret;
}

static gboolean handle_caps(GstNvStreamDemux *demux, GstEvent *event)
{
    GstCaps *caps = NULL;
    gint nspf = 0;
    gst_event_parse_caps(event, &caps);
    g_mutex_lock(&demux->lock);
    gst_caps_replace(&demux->sink_caps, caps);
    demux->is_audio = !caps_is_video(caps);
    demux->have_info = !demux->is_audio && gst_video_info_from_caps(&demux->sink_info, caps);
    demux->num_surfaces_per_frame = 1;
    if (caps && gst_caps_get_size(caps) > 0 &&
        gst_structure_get_int(gst_caps_get_structure(caps, 0), "num-surfaces-per-frame", &nspf) &&
        nspf > 0)
        demux->num_surfaces_per_frame = (guint)nspf;
    /* fork: the sink caps go to every stream and replace per-stream update-caps */
    g_hash_table_remove_all(demux->pad_caps);
    GstCaps *out = derive_src_caps(demux);
    g_mutex_unlock(&demux->lock);
    gst_event_unref(event);
    if (!out)
        return TRUE;
    GArray *pads = snapshot_srcpads(demux);
    for (guint i = 0; i < pads->len; i++) {
        SrcRef *r = &g_array_index(pads, SrcRef, i);
        send_stream_start_once(r->pad, r->index, NULL);
        gst_pad_push_event(r->pad, gst_event_new_caps(out));
    }
    snapshot_free(pads);
    gst_caps_unref(out);
    return TRUE;
}

/* Fork: GST_NVEVENT_STREAM_EOS marks that source ended and pushes a plain EOS on its
 * src pad only; the event itself is consumed. */
static gboolean handle_stream_eos(GstNvStreamDemux *demux, GstEvent *event)
{
    guint index = 0;
    gst_nvevent_parse_stream_eos(event, &index);
    gst_event_unref(event);
    g_mutex_lock(&demux->lock);
    g_hash_table_insert(demux->eos_flag, GUINT_TO_POINTER(index), GINT_TO_POINTER(1));
    GstPad *src = g_hash_table_lookup(demux->srcpads, GUINT_TO_POINTER(index));
    if (src)
        gst_object_ref(src);
    g_mutex_unlock(&demux->lock);
    if (!src)
        return TRUE;
    pad_setup(demux, src, index, TRUE);
    gboolean ret = gst_pad_push_event(src, gst_event_new_eos());
    gst_object_unref(src);
    return ret;
}

static gboolean gst_nvstreamdemux_sink_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    GstNvStreamDemux *demux = GST_NVSTREAMDEMUX(parent);
    guint type = (guint)GST_EVENT_TYPE(event);

    if (type == (guint)GST_NVEVENT_UPDATE_CAPS)
        return handle_update_caps(demux, event);
    if (type == (guint)GST_NVEVENT_PAD_ADDED || type == (guint)GST_NVEVENT_PAD_DELETED) {
        gst_event_unref(event);
        return TRUE;
    }
    if (type == (guint)GST_NVEVENT_STREAM_EOS)
        return handle_stream_eos(demux, event);

    switch (GST_EVENT_TYPE(event)) {
        case GST_EVENT_CAPS:
            return handle_caps(demux, event);
        case GST_EVENT_STREAM_START:
        case GST_EVENT_TAG:
            /* fork: each src pad gets its own stream-start; tags are dropped */
            gst_event_unref(event);
            return TRUE;
        case GST_EVENT_SEGMENT: {
            /* The fork waits for per-stream GST_NVEVENT_STREAM_SEGMENT. Our mux only
             * sends the plain segment, so it goes to every stream. */
            const GstSegment *seg = NULL;
            gst_event_parse_segment(event, &seg);
            gst_segment_copy_into(seg, &demux->segment);
            demux->have_segment = TRUE;
            gst_event_unref(event);
            GArray *pads = snapshot_srcpads(demux);
            for (guint i = 0; i < pads->len; i++) {
                SrcRef *r = &g_array_index(pads, SrcRef, i);
                pad_setup(demux, r->pad, r->index, FALSE);
                if (gst_pad_has_current_caps(r->pad))
                    gst_pad_push_event(r->pad, gst_event_new_segment(&demux->segment));
            }
            snapshot_free(pads);
            return TRUE;
        }
        case GST_EVENT_EOS: {
            /* The fork only honours per-stream GST_NVEVENT_STREAM_EOS. Our mux sends
             * one EOS once every input has ended, so it goes to every stream. */
            gst_event_unref(event);
            GArray *pads = snapshot_srcpads(demux);
            for (guint i = 0; i < pads->len; i++) {
                SrcRef *r = &g_array_index(pads, SrcRef, i);
                /* A stream that already ended keeps its single EOS. */
                g_mutex_lock(&demux->lock);
                gboolean ended = g_hash_table_contains(demux->eos_flag, GUINT_TO_POINTER(r->index));
                g_hash_table_insert(demux->eos_flag, GUINT_TO_POINTER(r->index),
                                    GINT_TO_POINTER(1));
                g_mutex_unlock(&demux->lock);
                if (ended)
                    continue;
                pad_setup(demux, r->pad, r->index, TRUE);
                gst_pad_push_event(r->pad, gst_event_new_eos());
            }
            snapshot_free(pads);
            return TRUE;
        }
        case GST_EVENT_FLUSH_STOP:
            /* upstream sends a fresh segment after the flush, and the flush
             * clears every src pad's EOS */
            demux->have_segment = FALSE;
            g_mutex_lock(&demux->lock);
            g_hash_table_remove_all(demux->eos_flag);
            g_mutex_unlock(&demux->lock);
            return gst_pad_event_default(pad, parent, event);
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
        GST_ERROR_OBJECT(element, "Pad should be named 'src_%%u' when requesting a pad");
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
    g_hash_table_remove(demux->eos_flag, GUINT_TO_POINTER(index));
    g_mutex_unlock(&demux->lock);
    gst_element_add_pad(element, pad);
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
    if (!g_hash_table_contains(demux->eos_flag, GUINT_TO_POINTER(index)))
        GST_ERROR_OBJECT(demux, "Demuxer EOS not received, release_pad cannot be called");
    g_hash_table_remove(demux->srcpads, GUINT_TO_POINTER(index));
    g_hash_table_remove(demux->eos_flag, GUINT_TO_POINTER(index));
    g_mutex_unlock(&demux->lock);
    gst_pad_set_active(pad, FALSE);
    gst_element_remove_pad(element, pad);
}

static void gst_nvstreamdemux_finalize(GObject *obj)
{
    GstNvStreamDemux *demux = GST_NVSTREAMDEMUX(obj);
    g_hash_table_destroy(demux->srcpads);
    g_hash_table_destroy(demux->pad_caps);
    g_hash_table_destroy(demux->eos_flag);
    gst_caps_replace(&demux->sink_caps, NULL);
    g_mutex_clear(&demux->lock);
    G_OBJECT_CLASS(gst_nvstreamdemux_parent_class)->finalize(obj);
}

static void gst_nvstreamdemux_class_init(GstNvStreamDemuxClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);

    GST_DEBUG_CATEGORY_INIT(gst_nvstreamdemux_debug, "nvstreamdemux", 0, "nvstreamdemux element");

    gobject_class->finalize = gst_nvstreamdemux_finalize;
    gst_element_class_set_static_metadata(element_class, "Stream demultiplexer 2", "Generic",
                                          "1-to-N pipes stream demultiplexing",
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
    demux->pad_caps = g_hash_table_new_full(NULL, NULL, NULL, (GDestroyNotify)gst_caps_unref);
    demux->eos_flag = g_hash_table_new(NULL, NULL);
    demux->num_surfaces_per_frame = 1;
    gst_video_info_init(&demux->sink_info);
    gst_segment_init(&demux->segment, GST_FORMAT_TIME);
    demux->sinkpad = gst_pad_new_from_static_template(&sink_tmpl, "sink");
    gst_pad_set_chain_function(demux->sinkpad, GST_DEBUG_FUNCPTR(gst_nvstreamdemux_chain));
    gst_pad_set_event_function(demux->sinkpad, GST_DEBUG_FUNCPTR(gst_nvstreamdemux_sink_event));
    gst_element_add_pad(GST_ELEMENT(demux), demux->sinkpad);
}

gboolean gst_nvstreamdemux_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvstreamdemux", GST_RANK_PRIMARY, GST_TYPE_NVSTREAMDEMUX);
}
