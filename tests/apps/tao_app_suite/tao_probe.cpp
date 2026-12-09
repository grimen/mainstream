/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 * External observer of unmodified TAO apps. Reads batch meta from GstMeta
 * because gst_buffer_get_nvds_batch_meta is hidden inside RTLD_LOCAL plugins.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <gst/gst.h>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "gstnvdsinfer.h"
#include "gstnvdsmeta.h"

static NvDsBatchMeta *batch_meta(GstBuffer *buffer)
{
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

static void emit_frame(const char *element, NvDsFrameMeta *frame)
{
    int frame_num = frame ? frame->frame_num : -1;
    for (NvDsMetaList *user_item = frame ? frame->frame_user_meta_list : nullptr; user_item;
         user_item = user_item->next) {
        auto *user = static_cast<NvDsUserMeta *>(user_item->data);
        if (!user || user->base_meta.meta_type != NVDSINFER_SEGMENTATION_META)
            continue;
        auto *seg = static_cast<NvDsInferSegmentationMeta *>(user->user_meta_data);
        if (!seg || !seg->class_map || seg->width == 0 || seg->height == 0)
            continue;
        unsigned total = seg->width * seg->height;
        unsigned ones = 0;
        for (unsigned i = 0; i < total; i++) {
            if (seg->class_map[i] == 1)
                ones++;
        }
        std::printf("TAO_APP_SUITE_SEG element=%s frame=%d coverage=%.9g\n", element, frame_num,
                    static_cast<double>(ones) / static_cast<double>(total));
    }
    for (NvDsMetaList *obj_item = frame ? frame->obj_meta_list : nullptr; obj_item;
         obj_item = obj_item->next) {
        auto *obj = static_cast<NvDsObjectMeta *>(obj_item->data);
        if (!obj)
            continue;
        float right = obj->rect_params.left + obj->rect_params.width;
        float bottom = obj->rect_params.top + obj->rect_params.height;
        std::printf("TAO_APP_SUITE_BOX element=%s frame=%d left=%.9g top=%.9g right=%.9g bottom=%.9g\n",
                    element, frame_num, obj->rect_params.left, obj->rect_params.top, right, bottom);
        if (obj->obj_label[0])
            std::printf("TAO_APP_SUITE_LABEL element=%s frame=%d label=%s\n", element, frame_num,
                        obj->obj_label);
        if (obj->mask_params.data && obj->mask_params.width && obj->mask_params.height) {
            unsigned total = obj->mask_params.width * obj->mask_params.height;
            unsigned hot = 0;
            float threshold = obj->mask_params.threshold;
            for (unsigned i = 0; i < total; i++) {
                if (obj->mask_params.data[i] >= threshold)
                    hot++;
            }
            std::printf("TAO_APP_SUITE_MASK element=%s frame=%d coverage=%.9g\n", element, frame_num,
                        static_cast<double>(hot) / static_cast<double>(total));
        }
        for (NvDsMetaList *class_item = obj->classifier_meta_list; class_item;
             class_item = class_item->next) {
            auto *classifier = static_cast<NvDsClassifierMeta *>(class_item->data);
            for (NvDsMetaList *label_item = classifier ? classifier->label_info_list : nullptr;
                 label_item; label_item = label_item->next) {
                auto *label = static_cast<NvDsLabelInfo *>(label_item->data);
                if (label && label->result_label[0])
                    std::printf("TAO_APP_SUITE_CLASS element=%s frame=%d label=%s\n", element, frame_num,
                                label->result_label);
            }
        }
    }
}

static GstPadProbeReturn observe_meta(GstPad *, GstPadProbeInfo *info, gpointer user)
{
    auto *element = static_cast<const char *>(user);
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = buffer ? batch_meta(buffer) : nullptr;
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (NvDsMetaList *item = batch->frame_meta_list; item; item = item->next)
        emit_frame(element ? element : "nvinfer", static_cast<NvDsFrameMeta *>(item->data));
    std::fflush(stdout);
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn observe_eos(GstPad *, GstPadProbeInfo *info, gpointer)
{
    GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
    if (event && GST_EVENT_TYPE(event) == GST_EVENT_EOS) {
        std::printf("TAO_APP_SUITE_EOS\n");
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
    const bool infer = std::strcmp(factory, "nvinfer") == 0;
    const bool sink = display_sink || std::strcmp(factory, "fakesink") == 0;
    if (!infer && !sink)
        return element;
    const char *pad_name = sink ? "sink" : "src";
    GstPad *pad = gst_element_get_static_pad(element, pad_name);
    if (!pad)
        return element;
    if (infer) {
        gchar *label = gst_element_get_name(element);
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, observe_meta, label, nullptr);
    }
    else
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, observe_eos, nullptr, nullptr);
    gst_object_unref(pad);
    return element;
}

/* gst-launch calls gst_parse_launchv. libgstreamer then calls
 * gst_element_factory_make directly, so LD_PRELOAD of that symbol never
 * sees the parsed elements. Walk the bin before PLAYING and attach there. */
static void attach_parsed(GstElement *element)
{
    if (!element)
        return;
    if (g_object_get_data(G_OBJECT(element), "tao_app_suite-probed"))
        return;
    g_object_set_data(G_OBJECT(element), "tao_app_suite-probed", element);
    GstElementFactory *feature = gst_element_get_factory(element);
    const gchar *factory =
        feature ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(feature)) : nullptr;
    if (!factory)
        return;
    const bool infer = std::strcmp(factory, "nvinfer") == 0;
    const bool sink = std::strcmp(factory, "fakesink") == 0;
    if (!infer && !sink)
        return;
    GstPad *pad = gst_element_get_static_pad(element, sink ? "sink" : "src");
    if (!pad)
        return;
    if (infer) {
        gchar *label = gst_element_get_name(element);
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, observe_meta, label, nullptr);
    }
    else
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, observe_eos, nullptr, nullptr);
    gst_object_unref(pad);
}

static void attach_parsed_tree(GstElement *root)
{
    if (!root)
        return;
    if (GST_IS_BIN(root)) {
        GstIterator *it = gst_bin_iterate_recurse(GST_BIN(root));
        GValue item = G_VALUE_INIT;
        while (gst_iterator_next(it, &item) == GST_ITERATOR_OK) {
            attach_parsed(GST_ELEMENT(g_value_get_object(&item)));
            g_value_unset(&item);
        }
        gst_iterator_free(it);
    }
    attach_parsed(root);
}

extern "C" GstElement *gst_parse_launchv(const gchar **argv, GError **error)
{
    using ParseV = GstElement *(*)(const gchar **, GError **);
    if (!real_dlsym)
        real_dlsym = reinterpret_cast<DlsymFn>(dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34"));
    auto *real = reinterpret_cast<ParseV>(real_dlsym(RTLD_NEXT, "gst_parse_launchv"));
    GstElement *pipeline = real ? real(argv, error) : nullptr;
    attach_parsed_tree(pipeline);
    return pipeline;
}

extern "C" GstElement *gst_element_factory_make(const gchar *factory, const gchar *name)
{
    return factory_make_impl(factory, name);
}

extern "C" void *dlsym(void *handle, const char *symbol)
{
    if (!real_dlsym)
        real_dlsym = reinterpret_cast<DlsymFn>(dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34"));
    void *sym = real_dlsym(handle, symbol);
    if (!resolving_make && symbol && std::strcmp(symbol, "gst_element_factory_make") == 0)
        return reinterpret_cast<void *>(gst_element_factory_make);
    return sym;
}
