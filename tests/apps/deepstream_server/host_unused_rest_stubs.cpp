/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Link-only adapters for the upstream app's alternate app-owned REST mode.
 * This CTest runs within_multiurisrcbin=1, so these must never be called.
 * The actual REST requests are handled by the runtime nvmultiurisrcbin.
 */
#include "rest_server_callbacks.h"
#include "gst-nvevent.h"
#include <yaml-cpp/yaml.h>

#define UNUSED_CALLBACK(name, type)                                                                \
    void name(type *, void *)                                                                      \
    {                                                                                              \
        g_error("unexpected app-owned REST callback: " #name);                                     \
    }
UNUSED_CALLBACK(s_appinstance_callback_impl, NvDsServerAppInstanceInfo)
UNUSED_CALLBACK(s_osd_callback_impl, NvDsServerOsdInfo)
UNUSED_CALLBACK(s_mux_callback_impl, NvDsServerMuxInfo)
UNUSED_CALLBACK(s_enc_callback_impl, NvDsServerEncInfo)
UNUSED_CALLBACK(s_conv_callback_impl, NvDsServerConvInfo)
UNUSED_CALLBACK(s_inferserver_callback_impl, NvDsServerInferServerInfo)
UNUSED_CALLBACK(s_infer_callback_impl, NvDsServerInferInfo)
UNUSED_CALLBACK(s_dec_callback_impl, NvDsServerDecInfo)
UNUSED_CALLBACK(s_roi_callback_impl, NvDsServerRoiInfo)
UNUSED_CALLBACK(s_stream_callback_impl, NvDsServerStreamInfo)

extern "C" {
NvDsYamlParserStatus nvds_parse_check_rest_server_with_app(gchar *path, const char *group,
                                                           gboolean *within)
{
    try {
        YAML::Node entry = YAML::LoadFile(path)[group];
        const YAML::Node value = entry["within_multiurisrcbin"];
        const std::string text = value ? value.as<std::string>() : "";
        *within = text == "1" || text == "true" || text == "yes";
        return NVDS_YAML_PARSER_SUCCESS;
    }
    catch (const YAML::Exception &) {
        return NVDS_YAML_PARSER_ERROR;
    }
}

NvDsYamlParserStatus nvds_parse_server_appctx(gchar *, const char *, AppCtx *)
{
    g_error("unexpected app-owned REST appctx parse");
    return NVDS_YAML_PARSER_ERROR;
}

NvDst_Handle_NvMultiUriSrcCreator gst_nvmultiurisrcbincreator_init(gchar *, NvDsMultiUriMode,
                                                                   GstDsNvStreammuxConfig *)
{
    g_error("unexpected app-owned creator init");
    return nullptr;
}

gboolean gst_nvmultiurisrcbincreator_add_source(NvDst_Handle_NvMultiUriSrcCreator,
                                                GstDsNvUriSrcConfig *)
{
    g_error("unexpected app-owned creator add");
    return FALSE;
}

GstElement *gst_nvmultiurisrcbincreator_get_bin(NvDst_Handle_NvMultiUriSrcCreator)
{
    g_error("unexpected app-owned creator get_bin");
    return nullptr;
}

void gst_nvmultiurisrcbincreator_deinit(NvDst_Handle_NvMultiUriSrcCreator)
{
    g_error("unexpected app-owned creator deinit");
}

/* PERF_MODE is off in this test, so its fakesink event probe never calls this. */
void gst_nvevent_parse_stream_eos(GstEvent *, guint *source_id)
{
    g_error("unexpected PERF_MODE stream-EOS parser");
    if (source_id)
        *source_id = 0;
}
}
