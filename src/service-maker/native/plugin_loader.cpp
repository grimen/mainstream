// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
//
// Loading of Service Maker plugin modules.
//
// plugin.h makes every module a GStreamer plugin: DS_CUSTOM_PLUGIN_DEFINE(name,
// ...) defines gst_plugin_<name>_get_desc(), the symbol gst_plugin_load_file()
// looks up in lib<name>.so, and returns ds_stub_define_custom_plugin()'s
// description. DS_CUSTOM_FACTORY_DEFINE_FULL gives the same library
// get_custom_factory_info(), register_component_factory() and
// get_custom_factory_product_param_spec(). Loading a module therefore loads
// the plugin, whose init registers the module's factory with CommonFactory.
// Modules are installed to service-maker/modules (src/service-maker/README.md).
#include <dlfcn.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <gst/gst.h>
#include "common_factory.hpp"
#include "factory_metadata.h"
#include "runtime_internal.hpp"

namespace deepstream {
namespace {
std::mutex spec_lock;
std::map<std::string, std::string> param_specs;

gboolean plugin_init(GstPlugin *plugin)
{
    // The module was opened by GStreamer; NOLOAD reaches the same handle. A
    // plugin registered statically has no file and so no module.
    const gchar *file = gst_plugin_get_filename(plugin);
    void *handle = file ? dlopen(file, RTLD_NOW | RTLD_NOLOAD) : nullptr;
    if (!handle)
        return FALSE;
    using Info = FactoryMetadata (*)();
    using Spec = const char *(*)();
    using Register = void (*)(const char *);
    auto info = reinterpret_cast<Info>(dlsym(handle, "get_custom_factory_info"));
    auto spec = reinterpret_cast<Spec>(dlsym(handle, "get_custom_factory_product_param_spec"));
    auto add = reinterpret_cast<Register>(dlsym(handle, "register_component_factory"));
    const bool factory = info && add;
    if (factory) {
        const FactoryMetadata metadata = info();
        const char *params = spec ? spec() : nullptr;
        {
            std::lock_guard<std::mutex> guard(spec_lock);
            param_specs[metadata.name] = params ? params : "";
        }
        add(metadata.name);
    }
    dlclose(handle);
    return factory;
}

bool valid_module_name(const std::string &name)
{
    if (name.empty())
        return false;
    for (const char c : name)
        if (!g_ascii_isalnum(c) && c != '_' && c != '-')
            return false;
    return true;
}

// GST_PLUGIN_PATH first, then service-maker/modules next to this library:
// <lib>/service-maker/modules in the build tree, <prefix>/service-maker/
// modules beside <prefix>/lib once installed.
void module_dirs(std::vector<std::string> &dirs)
{
    for (const char *variable : {"GST_PLUGIN_PATH_1_0", "GST_PLUGIN_PATH"}) {
        const char *value = g_getenv(variable);
        if (!value)
            continue;
        gchar **entries = g_strsplit(value, G_SEARCHPATH_SEPARATOR_S, -1);
        for (gchar **entry = entries; *entry; ++entry)
            if (**entry)
                dirs.emplace_back(*entry);
        g_strfreev(entries);
    }
    Dl_info self{};
    if (dladdr(reinterpret_cast<void *>(&plugin_init), &self) && self.dli_fname) {
        gchar *dir = g_path_get_dirname(self.dli_fname);
        dirs.push_back(std::string(dir) + "/service-maker/modules");
        dirs.push_back(std::string(dir) + "/../service-maker/modules");
        g_free(dir);
    }
}
}  // namespace

std::string module_param_spec(const std::string &factory)
{
    std::lock_guard<std::mutex> guard(spec_lock);
    const auto it = param_specs.find(factory);
    return it == param_specs.end() ? std::string() : it->second;
}

bool CommonFactory::_load(const std::string &plugin_name)
{
    auto &factory = getInstance();
    if (factory.getCustomFactory(plugin_name.c_str()))
        return true;
    if (!valid_module_name(plugin_name))
        return false;
    static std::mutex load_lock;
    std::lock_guard<std::mutex> guard(load_lock);
    if (!gst_is_initialized())
        gst_init(nullptr, nullptr);
    const std::string file = "lib" + plugin_name + ".so";
    std::vector<std::string> dirs;
    module_dirs(dirs);
    for (const auto &dir : dirs) {
        if (factory.getCustomFactory(plugin_name.c_str()))
            break;
        gchar *path = g_build_filename(dir.c_str(), file.c_str(), nullptr);
        if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
            GError *error = nullptr;
            GstPlugin *plugin = gst_plugin_load_file(path, &error);
            if (plugin)
                gst_object_unref(plugin);
            else {
                GST_WARNING("service maker module %s: %s", path, error ? error->message : "");
                g_clear_error(&error);
            }
        }
        g_free(path);
    }
    return factory.getCustomFactory(plugin_name.c_str()) != nullptr;
}
}  // namespace deepstream

// plugin.h: the description gst_plugin_<name>_get_desc() returns. GStreamer
// keeps the pointer, so each description lives as long as the process.
extern "C" void *ds_stub_define_custom_plugin(const char *name, const char *description,
                                              const char *version, const char *license)
{
    static std::mutex lock;
    static std::map<std::string, std::unique_ptr<GstPluginDesc>> descriptions;
    static std::vector<std::unique_ptr<gchar, decltype(&g_free)>> strings;
    std::lock_guard<std::mutex> guard(lock);
    const std::string key = name ? name : "";
    auto &desc = descriptions[key];
    if (!desc) {
        auto keep = [](const char *text) {
            strings.emplace_back(g_strdup(text ? text : ""), &g_free);
            return strings.back().get();
        };
        desc = std::make_unique<GstPluginDesc>();
        *desc = {};
        desc->major_version = GST_VERSION_MAJOR;
        desc->minor_version = GST_VERSION_MINOR;
        desc->name = keep(name);
        desc->description = keep(description);
        desc->plugin_init = deepstream::plugin_init;
        desc->version = keep(version);
        desc->license = keep(license);
        desc->source = keep("service-maker");
        desc->package = keep("DeepStream Service Maker modules");
        desc->origin = keep("service-maker/modules");
    }
    return desc.get();
}
