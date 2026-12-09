/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 * External observer of unchanged Service Maker temporal action apps. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <gst/gst.h>
#include <cstdio>
#include <cstring>

#include "gstnvdsmeta.h"
#include "nvdspreprocess_meta.h"

static const char *variant()
{
    const char *name = g_getenv("SERVICEMAKER_ACTION_3D_VARIANT");
    return name ? name : "unknown";
}

static NvDsBatchMeta *batch_meta(GstBuffer *buffer)
{
    /* gst_buffer_get_nvds_batch_meta is statically linked into each plugin.
     * Python loads those plugins RTLD_LOCAL, so dlsym(RTLD_DEFAULT) cannot
     * see it. The GstMeta registry itself is process-wide. */
    if (!buffer)
        return nullptr;
    const GstMetaInfo *info = gst_meta_get_info("NvDsMeta");
    if (!info)
        return nullptr;
    gpointer state = nullptr;
    for (GstMeta *gm = gst_buffer_iterate_meta(buffer, &state); gm;
         gm = gst_buffer_iterate_meta(buffer, &state)) {
        if (gm->info != info)
            continue;
        auto *meta = reinterpret_cast<NvDsMeta *>(gm);
        if (meta->meta_type == NVDS_BATCH_GST_META)
            return static_cast<NvDsBatchMeta *>(meta->meta_data);
    }
    return nullptr;
}

static GstPadProbeReturn observe_tensor(GstPad *, GstPadProbeInfo *info, gpointer)
{
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = buffer ? batch_meta(buffer) : nullptr;
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (GList *item = batch->batch_user_meta_list; item; item = item->next) {
        auto *user = static_cast<NvDsUserMeta *>(item->data);
        if (!user || user->base_meta.meta_type != NVDS_PREPROCESS_BATCH_META)
            continue;
        auto *preprocess = static_cast<GstNvDsPreProcessBatchMeta *>(user->user_meta_data);
        if (!preprocess || !preprocess->tensor_meta)
            continue;
        const auto &shape = preprocess->tensor_meta->tensor_shape;
        for (const auto &roi : preprocess->roi_vector) {
            unsigned source = roi.frame_meta ? roi.frame_meta->source_id : 999;
            int frame = roi.frame_meta ? roi.frame_meta->frame_num : -1;
            if (shape.size() == 5)
                std::printf("SERVICEMAKER_ACTION_3D_TENSOR variant=%s frame=%d roi=%u shape=%d,%d,%d,%d,%d\n",
                            variant(), frame, source, shape[0], shape[1], shape[2], shape[3],
                            shape[4]);
            else
                std::printf("SERVICEMAKER_ACTION_3D_TENSOR variant=%s frame=%d roi=%u shape=invalid\n", variant(),
                            frame, source);
        }
    }
    std::fflush(stdout);
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn observe_label(GstPad *, GstPadProbeInfo *info, gpointer)
{
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = buffer ? batch_meta(buffer) : nullptr;
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (GList *item = batch->batch_user_meta_list; item; item = item->next) {
        auto *user = static_cast<NvDsUserMeta *>(item->data);
        if (!user || user->base_meta.meta_type != NVDS_PREPROCESS_BATCH_META)
            continue;
        auto *preprocess = static_cast<GstNvDsPreProcessBatchMeta *>(user->user_meta_data);
        if (!preprocess)
            continue;
        for (const auto &roi : preprocess->roi_vector) {
            unsigned source = roi.frame_meta ? roi.frame_meta->source_id : 999;
            int frame = roi.frame_meta ? roi.frame_meta->frame_num : -1;
            for (GList *class_item = roi.classifier_meta_list; class_item;
                 class_item = class_item->next) {
                auto *classifier = static_cast<NvDsClassifierMeta *>(class_item->data);
                for (GList *label_item = classifier ? classifier->label_info_list : nullptr;
                     label_item; label_item = label_item->next) {
                    auto *label = static_cast<NvDsLabelInfo *>(label_item->data);
                    if (label)
                        std::printf("SERVICEMAKER_ACTION_3D_LABEL variant=%s frame=%d roi=%u label=%s\n",
                                    variant(), frame, source, label->result_label);
                }
            }
        }
    }
    std::fflush(stdout);
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn observe_eos(GstPad *, GstPadProbeInfo *info, gpointer)
{
    GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
    if (event && GST_EVENT_TYPE(event) == GST_EVENT_EOS) {
        std::printf("SERVICEMAKER_ACTION_3D_EOS variant=%s\n", variant());
        std::fflush(stdout);
    }
    return GST_PAD_PROBE_OK;
}

using FactoryMake = GstElement *(*)(const gchar *, const gchar *);
using DlsymFn = void *(*)(void *, const char *);

static DlsymFn real_dlsym = nullptr;
static int resolving_make = 0;

static FactoryMake real_factory_make()
{
    if (!real_dlsym)
        real_dlsym = reinterpret_cast<DlsymFn>(dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34"));
    resolving_make = 1;
    auto *fn = reinterpret_cast<FactoryMake>(real_dlsym(RTLD_NEXT, "gst_element_factory_make"));
    resolving_make = 0;
    return fn;
}

static GstElement *factory_make_impl(const gchar *factory, const gchar *name)
{
    static FactoryMake real_make = real_factory_make();
    if (!real_make || !factory)
        return nullptr;
    const bool display_sink =
        std::strcmp(factory, "nveglglessink") == 0 || std::strcmp(factory, "nv3dsink") == 0;
    GstElement *element = real_make(display_sink ? "fakesink" : factory, name);
    if (!element)
        return nullptr;
    if (display_sink)
        g_object_set(element, "sync", FALSE, nullptr);
    const char *pad_name = display_sink ? "sink" : "src";
    GstPadProbeCallback callback = nullptr;
    GstPadProbeType probe_type = GST_PAD_PROBE_TYPE_BUFFER;
    if (std::strcmp(factory, "nvdspreprocess") == 0)
        callback = observe_tensor;
    /* YAML names the element pgie. Flow.infer() names the same factory "infer". */
    else if (std::strcmp(factory, "nvinfer") == 0)
        callback = observe_label;
    else if (display_sink) {
        callback = observe_eos;
        probe_type = GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM;
    }
    if (!callback)
        return element;
    GstPad *pad = gst_element_get_static_pad(element, pad_name);
    if (pad) {
        gst_pad_add_probe(pad, probe_type, callback, nullptr, nullptr);
        gst_object_unref(pad);
    }
    return element;
}

extern "C" GstElement *gst_element_factory_make(const gchar *factory, const gchar *name)
{
    return factory_make_impl(factory, name);
}

/* Python GI resolves gst_element_factory_make through dlsym on libgstreamer,
 * which does not see an LD_PRELOAD interpose of that symbol. */
extern "C" void *dlsym(void *handle, const char *symbol)
{
    if (!real_dlsym)
        real_dlsym = reinterpret_cast<DlsymFn>(dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34"));
    void *sym = real_dlsym(handle, symbol);
    if (!resolving_make && std::strcmp(symbol, "gst_element_factory_make") == 0)
        return reinterpret_cast<void *>(gst_element_factory_make);
    return sym;
}
