/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 * Observe the unmodified tracker-3d app on the nvtracker src pad.
 * Records the negotiated caps and memory feature once.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>

#include <gst/gst.h>

typedef GstElement *(*FactoryMake)(const gchar *factoryname, const gchar *name);

static GstPadProbeReturn
tracker_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    static int printed;
    GstCaps *caps;
    gchar *text;
    const gchar *memory = "unknown";
    GstCapsFeatures *features;

    (void)user_data;
    if (printed || !(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    caps = gst_pad_get_current_caps(pad);
    if (!caps)
        return GST_PAD_PROBE_OK;
    features = gst_caps_get_features(caps, 0);
    if (features && gst_caps_features_contains(features, "memory:NVMM"))
        memory = "memory:NVMM";
    else if (features && gst_caps_features_contains(features, "memory:VAMemory"))
        memory = "memory:VAMemory";
    else
        memory = "memory:System";
    text = gst_caps_to_string(caps);
    fprintf(stdout, "TRACKER_3D_UNBLOCK_STREAM caps=%s memory_type=%s\n", text ? text : "", memory);
    fflush(stdout);
    g_free(text);
    gst_caps_unref(caps);
    printed = 1;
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
