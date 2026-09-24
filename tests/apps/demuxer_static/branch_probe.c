/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Observe the unmodified sample at its demux-to-queue links. Installing the
 * probe before gst_pad_link returns keeps the first buffer and EOS observable.
 */
#include <dlfcn.h>
#include <gst/gst.h>
#include <stdio.h>

static volatile gint buffers[2];
static volatile gint eos[2];
static volatile gint links[2];

static GstPadProbeReturn branch_probe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    guint id = GPOINTER_TO_UINT(data);
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        g_atomic_int_inc(&buffers[id]);
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
        if (event && GST_EVENT_TYPE(event) == GST_EVENT_EOS)
            g_atomic_int_inc(&eos[id]);
    }
    return GST_PAD_PROBE_OK;
}

GstPadLinkReturn gst_pad_link(GstPad *srcpad, GstPad *sinkpad)
{
    static GstPadLinkReturn (*real_link)(GstPad *, GstPad *);
    GstObject *src_parent = GST_OBJECT_PARENT(srcpad);
    GstObject *sink_parent = GST_OBJECT_PARENT(sinkpad);
    guint id;
    if (!real_link)
        *(void **)(&real_link) = dlsym(RTLD_NEXT, "gst_pad_link");
    if (src_parent && sink_parent && g_strcmp0(GST_OBJECT_NAME(src_parent), "nvstreamdemux") == 0 &&
        sscanf(GST_OBJECT_NAME(srcpad), "src_%u", &id) == 1 && id < 2 &&
        g_str_has_prefix(GST_OBJECT_NAME(sink_parent), "queue_")) {
        gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                          branch_probe, GUINT_TO_POINTER(id), NULL);
        g_atomic_int_inc(&links[id]);
    }
    return real_link(srcpad, sinkpad);
}

__attribute__((destructor)) static void report(void)
{
    if (g_atomic_int_get(&links[0]) + g_atomic_int_get(&links[1]) == 0)
        return;
    for (guint id = 0; id < 2; id++)
        printf("BRANCH %u links=%d buffers=%d eos=%d\n", id, g_atomic_int_get(&links[id]),
               g_atomic_int_get(&buffers[id]), g_atomic_int_get(&eos[id]));
    fflush(stdout);
}
