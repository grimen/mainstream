/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 * External probe for the unchanged deepstream-nvof-test app.
 * LD_PRELOAD observes the named elements when the app creates them; it does
 * not replace a decoder, flow element, metadata API, or output buffer. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <gst/gst.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "gstnvdsmeta.h"
#include "nvds_opticalflow_meta.h"
#include "nvbufsurface.h"

static unsigned flow_sequence;
static unsigned visual_sequence;

static NvDsOpticalFlowMeta *find_flow(GstBuffer *buffer)
{
    gpointer state = NULL;
    GstMeta *meta;
    NvDsBatchMeta *batch = NULL;
    NvDsOpticalFlowMeta *direct = NULL;
    while ((meta = gst_buffer_iterate_meta(buffer, &state))) {
        NvDsMeta *nvds;
        const char *api = meta->info ? g_type_name(meta->info->api) : NULL;
        if (!api || strcmp(api, "NvDsMetaApi") != 0)
            continue;
        nvds = (NvDsMeta *)meta;
        if (nvds->meta_type == NVDS_BATCH_GST_META)
            batch = (NvDsBatchMeta *)nvds->meta_data;
        if (nvds->meta_type == NVDS_OPTICAL_FLOW_META)
            direct = (NvDsOpticalFlowMeta *)nvds->meta_data;
    }
    if (batch) {
        for (NvDsMetaList *frame_node = batch->frame_meta_list; frame_node;
             frame_node = frame_node->next) {
            NvDsFrameMeta *frame = (NvDsFrameMeta *)frame_node->data;
            if (!frame)
                continue;
            for (NvDsMetaList *node = frame->frame_user_meta_list; node; node = node->next) {
                NvDsUserMeta *user = (NvDsUserMeta *)node->data;
                if (user && user->base_meta.meta_type == NVDS_OPTICAL_FLOW_META)
                    return (NvDsOpticalFlowMeta *)user->user_meta_data;
            }
        }
    }
    return direct;
}

static gboolean surface_is_cuda_device(GstBuffer *buffer)
{
    NvBufSurface *surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buffer),
                                                      g_quark_from_static_string("nvbufsurface"));
    if (surface)
        return surface->memType == NVBUF_MEM_CUDA_DEVICE;
    if (gst_buffer_n_memory(buffer) == 1) {
        GstMemory *memory = gst_buffer_peek_memory(buffer, 0);
        gsize size = memory ? gst_memory_get_sizes(memory, NULL, NULL) : 0;
        GstMapInfo map = GST_MAP_INFO_INIT;
        gboolean is_device = FALSE;
        if (size == sizeof(NvBufSurface) && gst_buffer_map(buffer, &map, GST_MAP_READ)) {
            if (map.size == sizeof(NvBufSurface))
                is_device = ((NvBufSurface *)map.data)->memType == NVBUF_MEM_CUDA_DEVICE;
            gst_buffer_unmap(buffer, &map);
        }
        return is_device;
    }
    return FALSE;
}

static long long hip_hit_count(void)
{
    static guint64 (*hits)(void);
    const char *path = g_getenv("OPTICAL_FLOW_NVOF_PLUGIN");
    void *module;
    if (!hits && path) {
        module = dlopen(path, RTLD_NOW | RTLD_NOLOAD);
        if (module)
            hits = dlsym(module, "gst_nv_of_hip_hits");
    }
    return hits ? (long long)hits() : -1;
}

static GstPadProbeReturn flow_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsOpticalFlowMeta *flow;
    double sum_x = 0.0, sum_y = 0.0;
    unsigned samples = 0;
    const char *memory;
    (void)pad;
    (void)user_data;
    if (!buffer)
        return GST_PAD_PROBE_OK;
    flow = find_flow(buffer);
    memory = surface_is_cuda_device(buffer) ? "cuda_device" : "other";
    if (flow && flow->data && flow->mv_size == sizeof(NvOFFlowVector) && flow->cols > 0 &&
        flow->rows > 0) {
        NvOFFlowVector *vectors = (NvOFFlowVector *)flow->data;
        for (unsigned y = flow->rows / 4; y < 3 * flow->rows / 4; y++) {
            for (unsigned x = flow->cols / 4; x < 3 * flow->cols / 4; x++) {
                NvOFFlowVector vector = vectors[y * flow->cols + x];
                sum_x += (double)vector.flowx / 32.0;
                sum_y += (double)vector.flowy / 32.0;
                samples++;
            }
        }
    }
    printf("OPTICAL_FLOW_FLOW frame=%u present=%u mean_x=%.4f mean_y=%.4f "
           "samples=%u mem=%s hip_hits=%lld\n",
           flow_sequence++, flow != NULL, samples ? sum_x / samples : 0.0,
           samples ? sum_y / samples : 0.0, samples, memory, hip_hit_count());
    fflush(stdout);
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn visual_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    GstCaps *caps;
    const GstStructure *structure;
    int width = 0, height = 0;
    (void)user_data;
    if (!GST_PAD_PROBE_INFO_BUFFER(info))
        return GST_PAD_PROBE_OK;
    caps = gst_pad_get_current_caps(pad);
    structure = caps ? gst_caps_get_structure(caps, 0) : NULL;
    if (structure) {
        gst_structure_get_int(structure, "width", &width);
        gst_structure_get_int(structure, "height", &height);
    }
    printf("OPTICAL_FLOW_VISUAL frame=%u width=%d height=%d\n", visual_sequence++, width, height);
    fflush(stdout);
    if (caps)
        gst_caps_unref(caps);
    return GST_PAD_PROBE_OK;
}

GstElement *gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    static GstElement *(*real_make)(const gchar *, const gchar *);
    GstElement *element;
    GstPad *pad;
    if (!real_make)
        real_make = dlsym(RTLD_NEXT, "gst_element_factory_make");
    if (!real_make)
        return NULL;
    element = real_make(factoryname, name);
    if (!element || !name)
        return element;
    if (strcmp(name, "nvopticalflow") == 0)
        pad = gst_element_get_static_pad(element, "src");
    else if (strcmp(name, "nvopticalflowvisual") == 0)
        pad = gst_element_get_static_pad(element, "src");
    else
        return element;
    if (!pad)
        return element;
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER,
                      strcmp(name, "nvopticalflow") == 0 ? flow_probe : visual_probe, NULL, NULL);
    gst_object_unref(pad);
    return element;
}
