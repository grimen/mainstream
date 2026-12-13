/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Test library for the public portable custom-library callback contract. */
#include "customlib.h"

#include <string.h>

typedef struct {
    guint created, initialized, events, processed, destroyed, properties, compatible_caps;
    guint property_sequence;
    guint gpu_id;
    gboolean caps_rgba, flags_received;
} ContractStats;

static ContractStats stats;

typedef struct {
    GstBaseTransform *element;
} ContractContext;

const ContractStats *ContractGetStats(void)
{
    return &stats;
}

void ContractResetStats(void)
{
    memset(&stats, 0, sizeof(stats));
}

void *CreateCustomAlgoCtx(NvDsCustomLibCreateParams *params)
{
    ContractContext *ctx = g_new0(ContractContext, 1);
    stats.created++;
    stats.gpu_id = params->gpu_id;
    stats.flags_received = params->dummy_meta_insert && params->fill_dummy_batch_meta;
    ctx->element = params->element;
    return ctx;
}

void DestroyCustomAlgoCtx(void *ctx)
{
    stats.destroyed++;
    g_free(ctx);
}

int SetInitParams(void *ctx, NvDsCustomLibCreateParams *params)
{
    GstCaps *rgba;
    (void)ctx;
    stats.initialized++;
    rgba = gst_caps_from_string("video/x-raw,format=RGBA");
    stats.caps_rgba = params->in_caps && params->out_caps &&
                      gst_caps_can_intersect(params->in_caps, rgba) &&
                      gst_caps_can_intersect(params->out_caps, rgba);
    gst_caps_unref(rgba);
    return 1;
}

int HandleEvent(void *ctx, GstEvent *event)
{
    (void)ctx;
    if (GST_EVENT_TYPE(event) == GST_EVENT_STREAM_START ||
        GST_EVENT_TYPE(event) == GST_EVENT_CAPS || GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT ||
        GST_EVENT_TYPE(event) == GST_EVENT_EOS)
        stats.events++;
    return 1;
}

GstCaps *GetCompatibleCaps(void *ctx, GstPadDirection direction, GstCaps *in_caps,
                           GstCaps *other_caps)
{
    (void)ctx;
    if ((direction == GST_PAD_SINK || direction == GST_PAD_SRC) && in_caps && other_caps)
        stats.compatible_caps++;
    if (g_getenv("CONTRACT_DS_TRUNCATE")) {
        /* What DeepStream's sample libraries do (deepstream-ipc-test-sr
         * vt_impl.cpp, gst-nvdsvideotemplate customlib_impl.cpp): othercaps is
         * theirs, truncated and made writable, and returned. */
        GstCaps *result;
        other_caps = gst_caps_truncate(other_caps);
        other_caps = gst_caps_make_writable(other_caps);
        result = gst_caps_ref(other_caps);
        gst_caps_unref(other_caps);
        return result;
    }
    if (g_getenv("CONTRACT_RESTRICT_RGBA")) {
        gst_caps_unref(other_caps);
        return gst_caps_from_string("video/x-raw,format=RGBA");
    }
    return other_caps;
}

int SetProperty(void *ctx, const char *key, const char *value)
{
    (void)ctx;
    if (g_strcmp0(key, "reject") == 0)
        return 0;
    if (g_strcmp0(key, "mode") == 0) {
        stats.properties++;
        if (g_strcmp0(value, "first") == 0)
            stats.property_sequence = stats.property_sequence * 10 + 1;
        else if (g_strcmp0(value, "second") == 0)
            stats.property_sequence = stats.property_sequence * 10 + 2;
    }
    return 1;
}

int ProcessBuffer(void *ctx, GstBuffer *buf)
{
    ContractContext *contract = ctx;
    stats.processed++;
    if (g_getenv("CONTRACT_ASYNC")) {
        GstFlowReturn flow =
            gst_pad_push(GST_BASE_TRANSFORM_SRC_PAD(contract->element), gst_buffer_ref(buf));
        return flow == GST_FLOW_OK ? NVDS_CUSTOM_BUFFER_ASYNC : NVDS_CUSTOM_BUFFER_ERROR;
    }
    return NVDS_CUSTOM_BUFFER_OK;
}

char *QueryProperties(void *ctx)
{
    (void)ctx;
    return g_strdup("mode:identity");
}
