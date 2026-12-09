// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// Read-only probe after the unmodified app's display-meta attachment probe.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <gst/gst.h>
#include "gstnvdsmeta.h"

struct CanResultMeta {
    float rotation;
};
static constexpr unsigned kCanResultMeta = NVDS_GST_CUSTOM_META + 100;

static FILE *capture_file()
{
    static FILE *out = [] {
        const char *path = std::getenv("CAN_ORIENTATION_CAPTURE");
        return path ? std::fopen(path, "w") : nullptr;
    }();
    return out;
}

static GstPadProbeReturn observe(GstPad *, GstPadProbeInfo *info, gpointer)
{
    FILE *out = capture_file();
    if (!out)
        return GST_PAD_PROBE_OK;
    auto *batch = gst_buffer_get_nvds_batch_meta(GST_BUFFER(info->data));
    if (!batch)
        return GST_PAD_PROBE_OK;
    static unsigned index = 0;
    for (NvDsMetaList *f = batch->frame_meta_list; f; f = f->next) {
        auto *frame = static_cast<NvDsFrameMeta *>(f->data);
        float angle = 0;
        bool has_result = false;
        for (NvDsMetaList *u = frame->frame_user_meta_list; u; u = u->next) {
            auto *user = static_cast<NvDsUserMeta *>(u->data);
            if (user->base_meta.meta_type == kCanResultMeta && user->user_meta_data) {
                angle = static_cast<CanResultMeta *>(user->user_meta_data)->rotation;
                has_result = true;
            }
        }
        std::fprintf(out, "{\"frame\":%u,\"angle_deg\":", index++);
        if (has_result)
            std::fprintf(out, "%.6f", angle);
        else
            std::fputs("null", out);
        std::fputs(",\"display_labels\":[", out);
        bool first = true;
        for (NvDsMetaList *d = frame->display_meta_list; d; d = d->next) {
            auto *display = static_cast<NvDsDisplayMeta *>(d->data);
            for (unsigned i = 0; i < display->num_labels; ++i) {
                const char *label = display->text_params[i].display_text;
                if (!label)
                    continue;
                std::fprintf(out, "%s\"%s\"", first ? "" : ",", label);
                first = false;
            }
        }
        std::fputs("]}\n", out);
    }
    std::fflush(out);
    return GST_PAD_PROBE_OK;
}

extern "C" gulong __real_gst_pad_add_probe(GstPad *, GstPadProbeType, GstPadProbeCallback, gpointer,
                                           GDestroyNotify);
extern "C" gulong __wrap_gst_pad_add_probe(GstPad *pad, GstPadProbeType mask,
                                           GstPadProbeCallback callback, gpointer data,
                                           GDestroyNotify destroy)
{
    gulong id = __real_gst_pad_add_probe(pad, mask, callback, data, destroy);
    GstObject *parent = gst_object_get_parent(GST_OBJECT(pad));
    bool match = parent && std::strcmp(GST_OBJECT_NAME(parent), "template_match") == 0 &&
                 std::strcmp(GST_OBJECT_NAME(pad), "src") == 0;
    if (parent)
        gst_object_unref(parent);
    if (match && (mask & GST_PAD_PROBE_TYPE_BUFFER))
        __real_gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, observe, nullptr, nullptr);
    return id;
}
