/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <gst/gst.h>
#define __HIP_PLATFORM_AMD__ 1
#include <hip/hip_runtime_api.h>
#include "nvbufsurface.h"
#include "gstnvdsmeta.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

GstElement *__real_gst_element_factory_make(const gchar *, const gchar *);

static int device_pointer(void *ptr)
{
    hipPointerAttribute_t attr;
    if (!ptr)
        return 0;
    if (hipPointerGetAttributes(&attr, ptr) != hipSuccess)
        return 0;
    return attr.type == hipMemoryTypeDevice;
}

typedef struct {
    int present;
    int mem;
    void *data;
} SurfaceView;

/* Copy the fields the probes need before unmapping a wrapped surface. */
static SurfaceView view_surface(GstBuffer *buffer)
{
    SurfaceView view = {0, -1, NULL};
    NvBufSurface *surface = NULL;
    GstMapInfo map = GST_MAP_INFO_INIT;
    int mapped = 0;
    if (!buffer)
        return view;
    surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buffer),
                                        g_quark_from_static_string("nvbufsurface"));
    if (!surface && gst_buffer_map(buffer, &map, GST_MAP_READ)) {
        mapped = 1;
        if (map.size >= sizeof(NvBufSurface))
            surface = (NvBufSurface *)map.data;
    }
    if (surface && surface->surfaceList && surface->numFilled > 0) {
        view.present = 1;
        view.mem = (int)surface->memType;
        view.data = surface->surfaceList[0].dataPtr;
    }
    if (mapped)
        gst_buffer_unmap(buffer, &map);
    return view;
}

static GstPadProbeReturn observe_appsrc(GstPad *pad, GstPadProbeInfo *info, gpointer unused)
{
    (void)pad;
    (void)unused;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
        if (GST_EVENT_TYPE(event) == GST_EVENT_CAPS) {
            GstCaps *caps = NULL;
            const char *expected = getenv("APPSRC_CUDA_EXPECT_FORMAT");
            gst_event_parse_caps(event, &caps);
            if (caps && gst_caps_get_size(caps) == 1 && expected &&
                gst_caps_features_contains(gst_caps_get_features(caps, 0), "memory:NVMM")) {
                const GstStructure *st = gst_caps_get_structure(caps, 0);
                const char *format = st ? gst_structure_get_string(st, "format") : NULL;
                if (format && strcmp(format, expected) == 0)
                    fprintf(stderr, "APPSRC_CUDA_APPSRC_NVMM format=%s\n", format);
                else
                    fprintf(stderr, "APPSRC_CUDA_CUDA_FAIL: appsrc format caps\n");
            }
            else
                fprintf(stderr, "APPSRC_CUDA_CUDA_FAIL: appsrc negotiated non-NVMM caps\n");
        }
    }
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        SurfaceView surface = view_surface(GST_PAD_PROBE_INFO_BUFFER(info));
        int device = surface.present && surface.mem == NVBUF_MEM_CUDA_DEVICE &&
                     device_pointer(surface.data);
        fprintf(stderr, "%s\n", device ? "APPSRC_CUDA_APPSRC_DEVICE_BUFFER"
                                       : "APPSRC_CUDA_CUDA_FAIL: appsrc buffer is not a device surface");
    }
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn observe_appsink(GstPad *pad, GstPadProbeInfo *info, gpointer unused)
{
    (void)pad;
    (void)unused;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
        if (GST_EVENT_TYPE(event) == GST_EVENT_EOS)
            fprintf(stderr, "APPSRC_CUDA_APPSINK_EOS\n");
    }
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        SurfaceView surface = view_surface(buffer);
        NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buffer);
        int mem = surface.present ? surface.mem : -1;
        int device =
            surface.present && surface.mem == NVBUF_MEM_CUDA_DEVICE && device_pointer(surface.data);
        int objects = 0;
        int vehicle = 0;
        int person = 0;
        int any = 0;
        if (batch) {
            for (NvDsMetaList *lf = batch->frame_meta_list; lf; lf = lf->next) {
                NvDsFrameMeta *frame = lf->data;
                for (NvDsMetaList *lo = frame->obj_meta_list; lo; lo = lo->next) {
                    NvDsObjectMeta *obj = lo->data;
                    any++;
                    if (obj->class_id == 0) {
                        vehicle++;
                        objects++;
                    }
                    if (obj->class_id == 2) {
                        person++;
                        objects++;
                    }
                }
            }
        }
        fprintf(stderr,
                "APPSRC_CUDA_APPSINK mem=%d device=%d objects=%d vehicle=%d person=%d any=%d\n", mem,
                device, objects, vehicle, person, any);
        if (!device)
            fprintf(stderr, "APPSRC_CUDA_CUDA_FAIL: appsink memType is not CUDA_DEVICE\n");
    }
    return GST_PAD_PROBE_OK;
}

GstElement *__wrap_gst_element_factory_make(const gchar *factory, const gchar *name)
{
    GstElement *element = __real_gst_element_factory_make(factory, name);
    if (element && strcmp(factory, "appsink") == 0 && name && strcmp(name, "app-sink") == 0) {
        GstPad *pad = gst_element_get_static_pad(element, "sink");
        if (pad) {
            gst_pad_add_probe(pad,
                              GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_BUFFER,
                              observe_appsink, NULL, NULL);
            gst_object_unref(pad);
        }
    }
    if (element && strcmp(factory, "appsrc") == 0) {
        GstPad *pad = gst_element_get_static_pad(element, "src");
        if (pad) {
            gst_pad_add_probe(pad,
                              GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_BUFFER,
                              observe_appsrc, NULL, NULL);
            gst_object_unref(pad);
        }
    }
    return element;
}
