/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * YAML for nvds3dfilter/bridge/mixer. GObject keys are config-file /
 * config-content (DS 9.1). v1 body: transform identity|scale, scale,
 * mem_type cpu|gpu, gpu_id. Mixer also stores config_body.force_sync
 * (default false) and config_body.timeout (milliseconds, default 33).
 * Unknown keys warn+continue. custom_lib_path is ignored (built-in
 * identity/scale; no NVIDIA CUDA custom libs).
 * mainstream change: onnx_file, config_path, and
 * postprocess_score_thresh select the portable lidar ONNX path.
 */
#include "ds3d_cfg.h"

#include <yaml-cpp/yaml.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

extern "C" void gst_nvds3d_cfg_init(GstNvDs3dCfg *cfg)
{
    if (!cfg)
        return;
    cfg->xform = GST_NVDS3D_XFORM_IDENTITY;
    cfg->scale = 1.0f;
    cfg->mem = GST_NVDS3D_MEM_CPU;
    cfg->gpu_id = 0;
    cfg->force_sync = FALSE;
    cfg->timeout_ms = 33;
    cfg->onnx_file[0] = '\0';
    cfg->config_path[0] = '\0';
    cfg->score_thresh = 0.4f;
}

static void copy_field(char *dest, size_t dest_n, const std::string &value)
{
    if (!dest || dest_n == 0)
        return;
    std::snprintf(dest, dest_n, "%s", value.c_str());
}

static void scan_scalars(const std::string &yaml, GstNvDs3dCfg *out)
{
    std::istringstream in(yaml);
    std::string line;
    while (std::getline(in, line)) {
        auto take = [&](const char *key, char *dest, size_t dest_n) {
            std::string prefix = std::string(key) + ":";
            auto pos = line.find(prefix);
            if (pos == std::string::npos)
                return;
            std::string value = line.substr(pos + prefix.size());
            while (!value.empty() && (value.front() == ' ' || value.front() == '\t' ||
                                      value.front() == '"' || value.front() == '\''))
                value.erase(value.begin());
            while (!value.empty() && (value.back() == '\r' || value.back() == ' ' ||
                                      value.back() == '"' || value.back() == '\''))
                value.pop_back();
            if (!value.empty())
                copy_field(dest, dest_n, value);
        };
        take("onnx_file", out->onnx_file, sizeof out->onnx_file);
        take("config_path", out->config_path, sizeof out->config_path);
        auto score = line.find("postprocess_score_thresh:");
        if (score != std::string::npos) {
            try {
                out->score_thresh =
                    std::stof(line.substr(score + std::strlen("postprocess_score_thresh:")));
            }
            catch (...) {
            }
        }
    }
}

static bool node_str(const YAML::Node &n, const char *key, std::string *out)
{
    if (!n || !n[key] || n[key].IsNull())
        return false;
    try {
        *out = n[key].as<std::string>();
        return !out->empty();
    }
    catch (...) {
        return false;
    }
}

static bool node_f32(const YAML::Node &n, const char *key, float *out)
{
    if (!n || !n[key] || n[key].IsNull())
        return false;
    try {
        *out = n[key].as<float>();
        return true;
    }
    catch (...) {
        return false;
    }
}

static bool node_u32(const YAML::Node &n, const char *key, unsigned *out)
{
    if (!n || !n[key] || n[key].IsNull())
        return false;
    try {
        *out = n[key].as<unsigned>();
        return true;
    }
    catch (...) {
        return false;
    }
}

static bool node_bool(const YAML::Node &n, const char *key, bool *out)
{
    if (!n || !n[key] || n[key].IsNull())
        return false;
    try {
        *out = n[key].as<bool>();
        return true;
    }
    catch (...) {
        try {
            std::string s = n[key].as<std::string>();
            if (s == "true" || s == "True" || s == "yes" || s == "1") {
                *out = true;
                return true;
            }
            if (s == "false" || s == "False" || s == "no" || s == "0") {
                *out = false;
                return true;
            }
        }
        catch (...) {
        }
        return false;
    }
}

static GstNvDs3dXform parse_xform(const std::string &s)
{
    if (s == "scale")
        return GST_NVDS3D_XFORM_SCALE;
    return GST_NVDS3D_XFORM_IDENTITY;
}

static GstNvDs3dMem parse_mem(const std::string &s)
{
    if (s == "gpu" || s == "hip" || s == "cuda" || s == "gpu-id")
        return GST_NVDS3D_MEM_HIP;
    return GST_NVDS3D_MEM_CPU;
}

static void apply_body(const YAML::Node &body, GstNvDs3dCfg *out)
{
    std::string s;
    float f = 1.0f;
    unsigned u = 0;
    bool b = false;
    if (node_str(body, "transform", &s))
        out->xform = parse_xform(s);
    if (node_f32(body, "scale", &f))
        out->scale = f;
    if (node_str(body, "mem_type", &s) || node_str(body, "mem-type", &s))
        out->mem = parse_mem(s);
    if (node_u32(body, "gpu_id", &u) || node_u32(body, "gpu-id", &u))
        out->gpu_id = u;
    if (node_bool(body, "force_sync", &b) || node_bool(body, "force-sync", &b))
        out->force_sync = b ? TRUE : FALSE;
    if (node_u32(body, "timeout", &u))
        out->timeout_ms = u;
    if (node_str(body, "onnx_file", &s))
        copy_field(out->onnx_file, sizeof out->onnx_file, s);
    if (node_str(body, "config_path", &s))
        copy_field(out->config_path, sizeof out->config_path, s);
    if (node_f32(body, "postprocess_score_thresh", &f))
        out->score_thresh = f;
}

static gboolean parse_docs(const std::string &yaml, GstNvDs3dCfg *out)
{
    try {
        auto docs = YAML::LoadAll(yaml);
        YAML::Node chosen(YAML::NodeType::Undefined);
        for (const auto &doc : docs) {
            if (!doc || doc.IsNull())
                continue;
            std::string type;
            if (node_str(doc, "type", &type)) {
                if (type == "ds3d::datafilter" || type == "ds3d::databridge" ||
                    type == "ds3d::datamixer") {
                    chosen = doc;
                    break;
                }
            }
            if (!chosen)
                chosen = doc;
        }
        if (!chosen)
            return TRUE;
        apply_body(chosen, out);
        if (chosen["config_body"] && chosen["config_body"].IsMap())
            apply_body(chosen["config_body"], out);
        scan_scalars(yaml, out);
        return TRUE;
    }
    catch (...) {
        scan_scalars(yaml, out);
        return out->onnx_file[0] != '\0';
    }
}

extern "C" gboolean gst_nvds3d_cfg_parse(const gchar *yaml, GstNvDs3dCfg *out)
{
    GstNvDs3dCfg tmp;
    if (!out)
        return FALSE;
    gst_nvds3d_cfg_init(&tmp);
    if (!yaml || !yaml[0]) {
        *out = tmp;
        return TRUE;
    }
    if (!parse_docs(yaml, &tmp))
        return FALSE;
    *out = tmp;
    return TRUE;
}

extern "C" gboolean gst_nvds3d_cfg_parse_file(const gchar *path, GstNvDs3dCfg *out)
{
    std::ifstream in;
    std::ostringstream ss;
    if (!path || !path[0] || !out)
        return FALSE;
    in.open(path);
    if (!in)
        return FALSE;
    ss << in.rdbuf();
    return gst_nvds3d_cfg_parse(ss.str().c_str(), out);
}
