/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 * Observe the unmodified MaskTracker app on the nvtracker src pad.
 * Records tracked id, bbox, and the mask the tracker attached.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>

#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "nvll_osd_struct.h"

typedef GstElement *(*FactoryMake)(const gchar *factoryname, const gchar *name);

static void
scan_mask(const NvOSD_MaskParams *mask, int *positive, int bounds[4])
{
    unsigned int y, x;
    int count = 0;
    int left = 0, top = 0, right = -1, bottom = -1;
    float thresh = mask->threshold > 0.f ? mask->threshold : 0.5f;

    bounds[0] = bounds[1] = bounds[2] = bounds[3] = 0;
    if (!mask->data || mask->width == 0 || mask->height == 0)
        return;
    for (y = 0; y < mask->height; y++) {
        for (x = 0; x < mask->width; x++) {
            if (mask->data[(size_t)y * mask->width + x] <= thresh)
                continue;
            if (count == 0) {
                left = right = (int)x;
                top = bottom = (int)y;
            } else {
                if ((int)x < left)
                    left = (int)x;
                if ((int)x > right)
                    right = (int)x;
                if ((int)y < top)
                    top = (int)y;
                if ((int)y > bottom)
                    bottom = (int)y;
            }
            count++;
        }
    }
    *positive = count;
    if (count > 0) {
        bounds[0] = left;
        bounds[1] = top;
        bounds[2] = right;
        bounds[3] = bottom;
    }
}

static GstPadProbeReturn
tracker_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    GstBuffer *buf;
    NvDsBatchMeta *batch;
    NvDsMetaList *frame_list;

    (void)pad;
    (void)user_data;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (frame_list = batch->frame_meta_list; frame_list; frame_list = frame_list->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)frame_list->data;
        NvDsMetaList *obj_list;
        if (!frame)
            continue;
        for (obj_list = frame->obj_meta_list; obj_list; obj_list = obj_list->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)obj_list->data;
            int positive = 0;
            int bounds[4] = {0, 0, 0, 0};
            if (!obj)
                continue;
            scan_mask(&obj->mask_params, &positive, bounds);
            fprintf(stdout,
                    "ISSUE466_OBJ frame=%d id=%llu left=%.4f top=%.4f width=%.4f height=%.4f "
                    "mw=%u mh=%u positive=%d b0=%d b1=%d b2=%d b3=%d\n",
                    frame->frame_num, (unsigned long long)obj->object_id, obj->rect_params.left,
                    obj->rect_params.top, obj->rect_params.width, obj->rect_params.height,
                    obj->mask_params.width, obj->mask_params.height, positive, bounds[0], bounds[1],
                    bounds[2], bounds[3]);
        }
        fprintf(stdout, "ISSUE466_FRAME frame=%d\n", frame->frame_num);
        fflush(stdout);
    }
    return GST_PAD_PROBE_OK;
}

GstElement *
gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    static FactoryMake real_make;
    GstElement *element;

    if (!real_make)
        real_make = (FactoryMake)dlsym(RTLD_NEXT, "gst_element_factory_make");
    element = real_make(factoryname, name);
    if (element && g_strcmp0(factoryname, "nvtracker") == 0) {
        GstPad *src = gst_element_get_static_pad(element, "src");
        if (src) {
            gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, tracker_probe, NULL, NULL);
            gst_object_unref(src);
        }
    }
    return element;
}
