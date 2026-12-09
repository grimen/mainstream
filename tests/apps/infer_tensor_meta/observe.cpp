// SPDX-FileCopyrightText: 2026 mainstream contributors
// SPDX-License-Identifier: Apache-2.0
// Adds a read-only probe after the sample's own tiler probe. The sample source is unchanged.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>

#include <gst/gst.h>
#include "gstnvdsmeta.h"
#include "gstnvdsinfer.h"

static FILE *capture_file()
{
    static FILE *out = [] {
        const char *path = std::getenv("INFER_TENSOR_META_CAPTURE");
        return path ? std::fopen(path, "w") : nullptr;
    }();
    return out;
}

static void emit_tensor(FILE *out, NvDsUserMeta *user, const char *scope)
{
    if (user->base_meta.meta_type != NVDSINFER_TENSOR_OUTPUT_META)
        return;
    auto *tensor = static_cast<NvDsInferTensorMeta *>(user->user_meta_data);
    if (!tensor)
        return;
    std::fprintf(out, "{\"kind\":\"tensor\",\"gie_id\":%u,\"scope\":\"%s\",\"layers\":[",
                 tensor->unique_id, scope);
    for (unsigned i = 0; i < tensor->num_output_layers; ++i) {
        auto *layer = &tensor->output_layers_info[i];
        std::fprintf(out, "%s{\"name\":\"%s\",\"dims\":[", i ? "," : "", layer->layerName);
        for (unsigned d = 0; d < layer->inferDims.numDims; ++d)
            std::fprintf(out, "%s%u", d ? "," : "", layer->inferDims.d[d]);
        std::fputs("]}", out);
    }
    std::fputs("]}\n", out);
}

static GstPadProbeReturn observe(GstPad *, GstPadProbeInfo *info, gpointer)
{
    FILE *out = capture_file();
    if (!out)
        return GST_PAD_PROBE_OK;
    auto *batch = gst_buffer_get_nvds_batch_meta(GST_BUFFER(info->data));
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (NvDsMetaList *f = batch->frame_meta_list; f; f = f->next) {
        auto *frame = static_cast<NvDsFrameMeta *>(f->data);
        for (NvDsMetaList *u = frame->frame_user_meta_list; u; u = u->next)
            emit_tensor(out, static_cast<NvDsUserMeta *>(u->data), "frame");
        unsigned count = 0;
        unsigned labels2 = 0, labels3 = 0;
        for (NvDsMetaList *o = frame->obj_meta_list; o; o = o->next) {
            ++count;
            auto *obj = static_cast<NvDsObjectMeta *>(o->data);
            for (NvDsMetaList *u = obj->obj_user_meta_list; u; u = u->next)
                emit_tensor(out, static_cast<NvDsUserMeta *>(u->data), "object");
            for (NvDsMetaList *c = obj->classifier_meta_list; c; c = c->next) {
                auto *classifier = static_cast<NvDsClassifierMeta *>(c->data);
                for (NvDsMetaList *l = classifier->label_info_list; l; l = l->next) {
                    auto *label = static_cast<NvDsLabelInfo *>(l->data);
                    if (!label->result_label[0])
                        continue;
                    if (classifier->unique_component_id == 2)
                        ++labels2;
                    if (classifier->unique_component_id == 3)
                        ++labels3;
                }
            }
        }
        std::fprintf(out, "{\"kind\":\"objects\",\"count\":%u,\"labels\":{\"2\":%s,\"3\":%s}}\n",
                     count, labels2 ? "[\"present\"]" : "[]", labels3 ? "[\"present\"]" : "[]");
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
    bool tiler = parent && std::strcmp(GST_OBJECT_NAME(parent), "tiler") == 0 &&
                 std::strcmp(GST_OBJECT_NAME(pad), "sink") == 0;
    if (parent)
        gst_object_unref(parent);
    if (tiler && (mask & GST_PAD_PROBE_TYPE_BUFFER))
        __real_gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, observe, nullptr, nullptr);
    return id;
}
