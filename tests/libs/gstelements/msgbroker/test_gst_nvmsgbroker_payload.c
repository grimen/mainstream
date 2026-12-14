/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract: nvmsgbroker dummy=false publishes NvDsPayload bytes attached as
 * NVDS_PAYLOAD_META (frozen nvdsmeta.h / nvdsmeta_schema.h) via nvds_msgapi_send
 * / file: adapter. dummy=true may still send the stub token (covered by
 * gst_nvmsgbroker / nvmsg_live). Not a mirror of the sink implementation.
 */
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

static const char k_json[] = "{\"objectId\":\"from-meta\"}";
static const char k_batch_json[] = "{\"objectId\":\"from-batch\"}";
static const char k_frame_json[] = "{\"objectId\":\"from-frame\"}";

static void payload_free(gpointer data, gpointer user)
{
    NvDsPayload *p = (NvDsPayload *)data;
    (void)user;
    if (!p)
        return;
    g_free(p->payload);
    g_free(p);
}

static void user_payload_free(gpointer data, gpointer user)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    (void)user;
    if (!um)
        return;
    payload_free(um->user_meta_data, NULL);
    um->user_meta_data = NULL;
}

static GstPadProbeReturn inject_payload(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    (void)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    if (!gst_buffer_is_writable(buf)) {
        buf = gst_buffer_make_writable(buf);
        GST_PAD_PROBE_INFO_DATA(info) = buf;
    }
    /* Buffer-level payload meta (non-empty + empty payload ignored cleanly). */
    NvDsPayload *p = g_new0(NvDsPayload, 1);
    p->payload = g_strdup(k_json);
    p->payloadSize = (guint)strlen(k_json);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, p, NULL, NULL, payload_free);
    if (m)
        m->meta_type = NVDS_PAYLOAD_META;
    else
        payload_free(p, NULL);

    NvDsPayload *empty_p = g_new0(NvDsPayload, 1);
    NvDsMeta *em = gst_buffer_add_nvds_meta(buf, empty_p, NULL, NULL, payload_free);
    if (em)
        em->meta_type = NVDS_PAYLOAD_META;
    else
        payload_free(empty_p, NULL);

    /* Batch-level and frame-level NVDS_PAYLOAD_META user metas (+ non-payload ignored). */
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    if (batch) {
        NvDsUserMeta *bm_skip = nvds_acquire_user_meta_from_pool(batch);
        if (bm_skip) {
            bm_skip->base_meta.meta_type = NVDS_USER_META;
            nvds_add_user_meta_to_batch(batch, bm_skip);
        }
        NvDsUserMeta *bm = nvds_acquire_user_meta_from_pool(batch);
        if (bm) {
            NvDsPayload *bp = g_new0(NvDsPayload, 1);
            bp->payload = g_strdup(k_batch_json);
            bp->payloadSize = (guint)strlen(k_batch_json);
            bm->base_meta.meta_type = NVDS_PAYLOAD_META;
            bm->user_meta_data = bp;
            bm->base_meta.release_func = user_payload_free;
            nvds_add_user_meta_to_batch(batch, bm);
        }
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
        if (fm) {
            fm->frame_num = 1;
            nvds_add_frame_meta_to_batch(batch, fm);
            NvDsUserMeta *fum = nvds_acquire_user_meta_from_pool(batch);
            if (fum) {
                NvDsPayload *fp = g_new0(NvDsPayload, 1);
                fp->payload = g_strdup(k_frame_json);
                fp->payloadSize = (guint)strlen(k_frame_json);
                fum->base_meta.meta_type = NVDS_PAYLOAD_META;
                fum->user_meta_data = fp;
                fum->base_meta.release_func = user_payload_free;
                nvds_add_user_meta_to_frame(fm, fum);
            }
        }
        NvDsMeta *bmeta = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                                   nvds_batch_meta_release_func);
        if (bmeta)
            bmeta->meta_type = NVDS_BATCH_GST_META;
        else
            nvds_destroy_batch_meta(batch);
    }
    return GST_PAD_PROBE_OK;
}

static int file_has_json(const char *dir)
{
    char path[768];
    snprintf(path, sizeof path, "%s/live", dir);
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    if (n <= 6)
        return 0;
    return strstr(buf, "from-meta") != NULL && strstr(buf, "from-batch") != NULL &&
           strstr(buf, "from-frame") != NULL;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    char path[512];
    snprintf(path, sizeof path, "%s/gstnvmsgbroker.so", GST_PLUGIN_DIR);
    GError *err = NULL;
    GstPlugin *pl = gst_plugin_load_file(path, &err);
    CHECK(pl != NULL, "load");
    if (!pl) {
        fprintf(stderr, "%s\n", err ? err->message : "?");
        return 1;
    }
    gst_object_unref(pl);

    char tmpl[] = "/tmp/nvmsg-broker-payload-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL, "mkdtemp");
    if (!dir)
        return 1;

    char *desc = g_strdup_printf("videotestsrc num-buffers=3 pattern=ball ! "
                                 "video/x-raw,format=NV12,width=64,height=64,framerate=30/1 ! "
                                 "identity name=id ! "
                                 "nvmsgbroker dummy=false conn-str=file:%s topic=live",
                                 dir);
    err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse");
    if (!pipe) {
        fprintf(stderr, "%s\n", err ? err->message : "?");
        return 1;
    }
    GstElement *id = gst_bin_get_by_name(GST_BIN(pipe), "id");
    CHECK(id != NULL, "identity");
    if (id) {
        GstPad *src = gst_element_get_static_pad(id, "src");
        CHECK(src != NULL, "identity src");
        if (src) {
            gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, inject_payload, NULL, NULL);
            gst_object_unref(src);
        }
        gst_object_unref(id);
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

    CHECK(file_has_json(dir), "file: published attached NVDS_PAYLOAD_META JSON");

    char live_path[768];
    snprintf(live_path, sizeof live_path, "%s/live", dir);
    (void)unlink(live_path);
    (void)rmdir(dir);

    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("gst nvmsgbroker payload meta: ok\n");
    return 0;
}
