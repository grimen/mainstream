// SPDX-FileCopyrightText: 2026 mainstream contributors
// SPDX-License-Identifier: Apache-2.0

#include <dlfcn.h>
#include <gst/gst.h>
#include <gstnvdsmeta.h>
#include <nvdsmeta.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <string>

namespace {
using AddProbe = gulong (*)(GstPad *, GstPadProbeType, GstPadProbeCallback, gpointer,
                            GDestroyNotify);
std::mutex trace_mutex;
std::set<GstPad *> installed_outputs;
std::set<GstPad *> runtime_recorded;

void write_runtime(FILE *output, const char *kind, const char *value)
{
    std::string sanitized = value == nullptr ? "unknown" : value;
    std::replace(sanitized.begin(), sanitized.end(), '\t', ' ');
    std::replace(sanitized.begin(), sanitized.end(), '\n', ' ');
    std::fprintf(output, "RUNTIME\t%s\t%s\n", kind, sanitized.c_str());
}

AddProbe resolve_add_probe()
{
    void *symbol = dlsym(RTLD_NEXT, "gst_pad_add_probe");
    AddProbe function = nullptr;
    static_assert(sizeof(function) == sizeof(symbol));
    std::memcpy(&function, &symbol, sizeof(function));
    return function;
}

GstPadProbeReturn trace_metadata(GstPad *pad, GstPadProbeInfo *info, gpointer)
{
    const char *path = std::getenv("ISSUE462_TRACE_PATH");
    if (path == nullptr || *path == '\0')
        return GST_PAD_PROBE_OK;
    auto *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    auto *batch = gst_buffer_get_nvds_batch_meta(buffer);
    if (batch == nullptr)
        return GST_PAD_PROBE_OK;
    std::lock_guard<std::mutex> lock(trace_mutex);
    FILE *output = std::fopen(path, "a");
    if (output == nullptr)
        return GST_PAD_PROBE_OK;
    if (runtime_recorded.insert(pad).second) {
        GstCaps *caps = gst_pad_get_current_caps(pad);
        gchar *caps_text = caps == nullptr ? nullptr : gst_caps_to_string(caps);
        write_runtime(output, "CAPS", caps_text);
        g_free(caps_text);
        if (caps != nullptr)
            gst_caps_unref(caps);
        const guint memory_count = gst_buffer_n_memory(buffer);
        std::string memory_description = "blocks=" + std::to_string(memory_count);
        for (guint index = 0; index < memory_count; ++index) {
            GstMemory *memory = gst_buffer_peek_memory(buffer, index);
            const char *allocator = memory != nullptr && memory->allocator != nullptr
                                        ? GST_OBJECT_NAME(memory->allocator)
                                        : "none";
            memory_description += ";allocator=";
            memory_description += allocator == nullptr ? "unnamed" : allocator;
        }
        write_runtime(output, "MEMORY", memory_description.c_str());
    }
    for (NvDsMetaList *frame_node = batch->frame_meta_list; frame_node != nullptr;
         frame_node = frame_node->next) {
        const auto *frame = static_cast<NvDsFrameMeta *>(frame_node->data);
        for (NvDsMetaList *object_node = frame->obj_meta_list; object_node != nullptr;
             object_node = object_node->next) {
            const auto *object = static_cast<NvDsObjectMeta *>(object_node->data);
            std::fprintf(output, "OBJECT\t%u\t%u\t%d\n", frame->frame_num, frame->source_id,
                         object->unique_component_id);
        }
    }
    std::fclose(output);
    return GST_PAD_PROBE_OK;
}

bool is_merged_output(GstPad *pad)
{
    if (std::strcmp(GST_PAD_NAME(pad), "sink") != 0)
        return false;
    GstElement *parent = gst_pad_get_parent_element(pad);
    if (parent == nullptr)
        return false;
    GstElementFactory *factory = gst_element_get_factory(parent);
    const char *name =
        factory == nullptr ? nullptr : gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
    const bool matches = name != nullptr && std::strcmp(name, "nvdsosd") == 0 &&
                         std::strcmp(GST_ELEMENT_NAME(parent), "nvosd0") == 0;
    gst_object_unref(parent);
    return matches;
}

void record_output_attachment(GstPad *pad)
{
    const char *path = std::getenv("ISSUE462_TRACE_PATH");
    if (path == nullptr || *path == '\0')
        return;
    FILE *output = std::fopen(path, "a");
    if (output != nullptr) {
        std::fputs("OUTPUT\tnvosd0\n", output);
        GstElement *parent = gst_pad_get_parent_element(pad);
        if (parent != nullptr) {
            GstElementFactory *factory = gst_element_get_factory(parent);
            const char *factory_name =
                factory == nullptr ? "unknown"
                                   : gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
            const char *plugin_name =
                factory == nullptr
                    ? "unknown"
                    : gst_plugin_feature_get_plugin_name(GST_PLUGIN_FEATURE(factory));
            std::string identity = std::string(factory_name == nullptr ? "unknown" : factory_name) +
                                   ";plugin=" + (plugin_name == nullptr ? "unknown" : plugin_name);
            write_runtime(output, "PLUGIN", identity.c_str());
            if (g_object_class_find_property(G_OBJECT_GET_CLASS(parent), "gpu-id") != nullptr) {
                guint gpu_id = 0;
                g_object_get(parent, "gpu-id", &gpu_id, nullptr);
                write_runtime(output, "DEVICE_PROPERTY", std::to_string(gpu_id).c_str());
            }
            gst_object_unref(parent);
        }
        std::fclose(output);
    }
}
}  // namespace

extern "C" gulong gst_pad_add_probe(GstPad *pad, GstPadProbeType mask, GstPadProbeCallback callback,
                                    gpointer user_data, GDestroyNotify destroy_data)
{
    static AddProbe real_add_probe = resolve_add_probe();
    if (real_add_probe == nullptr) {
        std::fputs("issue_462 metadata tap: cannot resolve gst_pad_add_probe\n", stderr);
        std::abort();
    }
    if (is_merged_output(pad)) {
        bool attach = false;
        {
            std::lock_guard<std::mutex> lock(trace_mutex);
            attach = installed_outputs.insert(pad).second;
            if (attach)
                record_output_attachment(pad);
        }
        if (attach)
            real_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, trace_metadata, nullptr, nullptr);
    }
    return real_add_probe(pad, mask, callback, user_data, destroy_data);
}
