/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Count nvstreamdemux request pads in the unmodified sample. */
#include <dlfcn.h>
#include <gst/gst.h>
#include <stdio.h>

static volatile gint requested;
static volatile gint released;
static volatile gint observed;
static volatile gint destroyed;

static void demux_destroyed(gpointer data, GObject *object)
{
    (void)data;
    (void)object;
    g_atomic_int_set(&destroyed, 1);
}

GstPad *gst_element_request_pad_simple(GstElement *element, const gchar *name)
{
    static GstPad *(*real_request)(GstElement *, const gchar *);
    GstPad *pad;
    if (!real_request)
        *(void **)(&real_request) = dlsym(RTLD_NEXT, "gst_element_request_pad_simple");
    pad = real_request(element, name);
    if (pad && g_strcmp0(GST_OBJECT_NAME(element), "demuxer") == 0) {
        if (g_atomic_int_compare_and_exchange(&observed, 0, 1))
            g_object_weak_ref(G_OBJECT(element), demux_destroyed, NULL);
        g_atomic_int_inc(&requested);
    }
    return pad;
}

void gst_element_release_request_pad(GstElement *element, GstPad *pad)
{
    static void (*real_release)(GstElement *, GstPad *);
    if (!real_release)
        *(void **)(&real_release) = dlsym(RTLD_NEXT, "gst_element_release_request_pad");
    if (pad && g_strcmp0(GST_OBJECT_NAME(element), "demuxer") == 0)
        g_atomic_int_inc(&released);
    real_release(element, pad);
}

__attribute__((destructor)) static void report(void)
{
    printf("DEMUX_PADS requested=%d released=%d destroyed=%d\n", g_atomic_int_get(&requested),
           g_atomic_int_get(&released), g_atomic_int_get(&destroyed));
    fflush(stdout);
}
