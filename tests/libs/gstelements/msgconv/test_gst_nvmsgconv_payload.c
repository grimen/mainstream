/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract: nvmsgconv dummy-payload=true attaches NvDsPayload as user meta of
 * type NVDS_PAYLOAD_META (frozen includes/nvdsmeta.h / nvdsmeta_schema.h) so a
 * downstream sink can read it from the GstBuffer or NvDsBatchMeta lists.
 * Derived from those headers + DS nvmsgconv ! nvmsgbroker shape, not from the
 * element implementation.
 */
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"

#ifndef GST_PLUGIN_DIR
#define GST_PLUGIN_DIR "."
#endif

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_payload_hits;

static int payload_bytes_have_object_id(const NvDsPayload *p)
{
    if (!p || !p->payload || p->payloadSize == 0)
        return 0;
    char tmp[2048];
    size_t n = p->payloadSize < sizeof tmp - 1 ? p->payloadSize : sizeof tmp - 1;
    memcpy(tmp, p->payload, n);
    tmp[n] = 0;
    return strstr(tmp, "objectId") != NULL;
}

static void scan_user_list(NvDsMetaList *list)
{
    for (NvDsMetaList *l = list; l; l = l->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        if (!um || um->base_meta.meta_type != NVDS_PAYLOAD_META)
            continue;
        if (payload_bytes_have_object_id((NvDsPayload *)um->user_meta_data))
            g_payload_hits++;
    }
}

static GstPadProbeReturn src_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    (void)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;

    gpointer state = NULL;
    GstMeta *gm;
    while ((gm = gst_buffer_iterate_meta(buf, &state))) {
        if (gm->info != nvds_meta_get_info())
            continue;
        NvDsMeta *m = (NvDsMeta *)gm;
        if (m->meta_type == NVDS_PAYLOAD_META &&
            payload_bytes_have_object_id((NvDsPayload *)m->meta_data))
            g_payload_hits++;
    }

    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (batch) {
        scan_user_list(batch->batch_user_meta_list);
        for (NvDsMetaList *f = batch->frame_meta_list; f; f = f->next) {
            NvDsFrameMeta *fm = (NvDsFrameMeta *)f->data;
            if (fm)
                scan_user_list(fm->frame_user_meta_list);
        }
    }
    return GST_PAD_PROBE_OK;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    char path[512];
    snprintf(path, sizeof path, "%s/gstnvmsgconv.so", GST_PLUGIN_DIR);
    GError *err = NULL;
    GstPlugin *pl = gst_plugin_load_file(path, &err);
    CHECK(pl != NULL, "load plugin");
    if (!pl) {
        fprintf(stderr, "%s\n", err ? err->message : "?");
        return 1;
    }
    gst_object_unref(pl);

    err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=4 pattern=ball ! "
                         "video/x-raw,format=NV12,width=64,height=64,framerate=30/1 ! "
                         "nvmsgconv dummy-payload=true name=conv ! fakesink sync=false",
                         &err);
    CHECK(pipe != NULL, "parse");
    if (!pipe) {
        fprintf(stderr, "%s\n", err ? err->message : "?");
        return 1;
    }
    GstElement *conv = gst_bin_get_by_name(GST_BIN(pipe), "conv");
    CHECK(conv != NULL, "named conv");
    if (conv) {
        GstPad *src = gst_element_get_static_pad(conv, "src");
        CHECK(src != NULL, "conv src pad");
        if (src) {
            gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, src_probe, NULL, NULL);
            gst_object_unref(src);
        }
        gst_object_unref(conv);
    }

    gst_element_set_state(pipe, GST_STATE_PLAYING);
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS");
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);

    CHECK(g_payload_hits >= 1, "NVDS_PAYLOAD_META with msg2p objectId on buffer/batch");

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("gst nvmsgconv payload meta: ok (%d)\n", g_payload_hits);
    return 0;
}
