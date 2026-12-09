// SPDX-FileCopyrightText: Copyright (c) 2026 mainstream contributors
// SPDX-License-Identifier: Apache-2.0
// Passive metadata observer for the unmodified action sample.
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

#include <cstring>
#include <gst/gst.h>
#include <gstnvdsmeta.h>
#include <nvdspreprocess_meta.h>

#include <string>

namespace {

int trace_fd = -1;
pthread_mutex_t trace_lock = PTHREAD_MUTEX_INITIALIZER;
const char *nonce = nullptr;

std::string quote(const char *value)
{
    std::string out = "\"";
    if (value) {
        for (const unsigned char *p = reinterpret_cast<const unsigned char *>(value); *p; ++p) {
            switch (*p) {
                case '"':
                    out += "\\\"";
                    break;
                case '\\':
                    out += "\\\\";
                    break;
                case '\n':
                    out += "\\n";
                    break;
                case '\r':
                    out += "\\r";
                    break;
                case '\t':
                    out += "\\t";
                    break;
                default:
                    if (*p < 0x20) {
                        char escaped[7];
                        snprintf(escaped, sizeof escaped, "\\u%04x", *p);
                        out += escaped;
                    }
                    else {
                        out += static_cast<char>(*p);
                    }
            }
        }
    }
    out += '"';
    return out;
}

void emit(const std::string &body)
{
    if (trace_fd < 0 || !nonce)
        return;
    const std::string line =
        "{\"pid\":" + std::to_string(getpid()) + ",\"nonce\":" + quote(nonce) + "," + body + "}\n";
    pthread_mutex_lock(&trace_lock);
    const char *data = line.data();
    size_t remaining = line.size();
    while (remaining) {
        ssize_t wrote = write(trace_fd, data, remaining);
        if (wrote <= 0)
            break;
        data += wrote;
        remaining -= static_cast<size_t>(wrote);
    }
    pthread_mutex_unlock(&trace_lock);
}

using BatchGetter = NvDsBatchMeta *(*)(GstBuffer *);

/* The CPU fixture exports this symbol. Plugin builds keep it inside an
 * RTLD_LOCAL module, so a preload dlsym(RTLD_DEFAULT) misses it. Walk the
 * GstMeta list with the same rules as gst_buffer_get_nvds_batch_meta. */
NvDsBatchMeta *batch_from_buffer(GstBuffer *buffer)
{
    static BatchGetter exported = nullptr;
    static bool looked = false;
    if (!looked) {
        exported = reinterpret_cast<BatchGetter>(
            dlsym(RTLD_DEFAULT, "gst_buffer_get_nvds_batch_meta"));
        looked = true;
    }
    if (exported)
        return exported(buffer);
    if (!buffer)
        return nullptr;
    const GstMetaInfo *info = gst_meta_get_info("NvDsMeta");
    if (!info)
        return nullptr;
    gpointer state = nullptr;
    while (GstMeta *gm = gst_buffer_iterate_meta(buffer, &state)) {
        if (gm->info != info)
            continue;
        auto *meta = reinterpret_cast<NvDsMeta *>(gm);
        if (meta->meta_type == NVDS_BATCH_GST_META)
            return static_cast<NvDsBatchMeta *>(meta->meta_data);
    }
    return nullptr;
}

GstPadProbeReturn observe_buffer(GstPad *pad, GstPadProbeInfo *info, gpointer)
{
    if (!(info->type & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = batch_from_buffer(buffer);
    if (!batch)
        return GST_PAD_PROBE_OK;

    GstCaps *caps = gst_pad_get_current_caps(pad);
    gchar *caps_text = caps ? gst_caps_to_string(caps) : nullptr;
    const std::string caps_json = quote(caps_text);
    g_free(caps_text);
    if (caps)
        gst_caps_unref(caps);

    for (GList *item = batch->batch_user_meta_list; item; item = item->next) {
        auto *user = static_cast<NvDsUserMeta *>(item->data);
        if (!user || user->base_meta.meta_type != NVDS_PREPROCESS_BATCH_META)
            continue;
        auto *prep = static_cast<GstNvDsPreProcessBatchMeta *>(user->user_meta_data);
        if (!prep || !prep->tensor_meta)
            continue;

        std::string body = "\"kind\":\"buffer\",\"caps\":" + caps_json +
                           ",\"gpu_id\":" + std::to_string(prep->tensor_meta->gpu_id) +
                           ",\"shape\":[";
        for (size_t i = 0; i < prep->tensor_meta->tensor_shape.size(); ++i) {
            if (i)
                body += ',';
            body += std::to_string(prep->tensor_meta->tensor_shape[i]);
        }
        body += "],\"rois\":[";
        bool first_roi = true;
        for (const NvDsRoiMeta &roi : prep->roi_vector) {
            if (!first_roi)
                body += ',';
            first_roi = false;
            const guint source = roi.frame_meta ? roi.frame_meta->source_id : G_MAXUINT;
            const gint frame = roi.frame_meta ? roi.frame_meta->frame_num : -1;
            std::string label;
            for (GList *cls_item = roi.classifier_meta_list; cls_item && label.empty();
                 cls_item = cls_item->next) {
                auto *cls = static_cast<NvDsClassifierMeta *>(cls_item->data);
                if (!cls)
                    continue;
                for (GList *label_item = cls->label_info_list; label_item;
                     label_item = label_item->next) {
                    auto *info = static_cast<NvDsLabelInfo *>(label_item->data);
                    if (!info)
                        continue;
                    const char *observed =
                        info->pResult_label ? info->pResult_label : info->result_label;
                    if (observed && *observed) {
                        label = observed;
                        break;
                    }
                }
            }
            // This configuration has one ROI per source, so its ROI ID is source ID.
            body += "{\"source_id\":" + std::to_string(source) +
                    ",\"roi_id\":" + std::to_string(source) +
                    ",\"frame_num\":" + std::to_string(frame) +
                    ",\"label\":" + quote(label.c_str()) + "}";
        }
        body += "]";
        emit(body);
    }
    return GST_PAD_PROBE_OK;
}

struct Watch {
    GstBusFunc original;
    gpointer data;
};

gboolean observe_bus(GstBus *bus, GstMessage *message, gpointer data)
{
    auto *watch = static_cast<Watch *>(data);
    if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS) {
        emit("\"kind\":\"bus\",\"message\":\"eos\"");
    }
    else if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
        emit("\"kind\":\"bus\",\"message\":\"error\"");
    }
    return watch->original(bus, message, watch->data);
}

}  // namespace

__attribute__((constructor)) static void start_probe()
{
    const char *path = getenv("ACTION_TENSOR_EVIDENCE_TRACE");
    nonce = getenv("ACTION_TENSOR_EVIDENCE_NONCE");
    if (!path || !nonce || !*nonce)
        return;
    trace_fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (trace_fd >= 0)
        emit("\"kind\":\"start\"");
}

__attribute__((destructor)) static void stop_probe()
{
    if (trace_fd >= 0)
        close(trace_fd);
}

extern "C" gulong gst_pad_add_probe(GstPad *pad, GstPadProbeType mask, GstPadProbeCallback callback,
                                    gpointer data, GDestroyNotify destroy)
{
    using Original =
        gulong (*)(GstPad *, GstPadProbeType, GstPadProbeCallback, gpointer, GDestroyNotify);
    auto original = reinterpret_cast<Original>(dlsym(RTLD_NEXT, "gst_pad_add_probe"));
    if (!original)
        return 0;
    GstElement *parent = gst_pad_get_parent_element(pad);
    const char *name = parent ? GST_OBJECT_NAME(parent) : nullptr;
    const bool inference_pad = name && (!strcmp(name, "primary-nvinference-engine") ||
                                        !strcmp(name, "primary-triton-nvinference"));
    if (trace_fd >= 0 && callback && inference_pad && (mask & GST_PAD_PROBE_TYPE_BUFFER)) {
        original(pad, GST_PAD_PROBE_TYPE_BUFFER, observe_buffer, nullptr, nullptr);
    }
    if (parent)
        gst_object_unref(parent);
    return original(pad, mask, callback, data, destroy);
}

extern "C" guint gst_bus_add_watch(GstBus *bus, GstBusFunc callback, gpointer data)
{
    using Original = guint (*)(GstBus *, GstBusFunc, gpointer);
    auto original = reinterpret_cast<Original>(dlsym(RTLD_NEXT, "gst_bus_add_watch"));
    if (!original)
        return 0;
    if (trace_fd < 0 || !callback)
        return original(bus, callback, data);
    // GStreamer owns this watch until process teardown; the sample adds it once.
    auto *watch = new Watch{callback, data};
    return original(bus, observe_bus, watch);
}
