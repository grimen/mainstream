/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvmultiurisrcbin REST backend on nvds_rest_server (includes/nvds_rest_server.h,
 * src/libs/nvds_rest_server). Mirrors the DS 9.1 rest_api_server_start()
 * callback set of gstdsnvmultiurisrcbin.cpp: stream, get_request, appinstance,
 * mux, dec, conv, and the infer / nvtracker / analytics reload routes (#381),
 * which push the gst-nvdscustomevent.h events out of the bin src pad. The
 * roi / inferserver / enc / osd / embedding callbacks are not registered
 * (the server answers 501).
 */
#include "gst-nvdscustomevent.h"
#include "nvds_rest_server.h"

#include <string>

extern "C" {
#include "rest.h"
}

struct GstNvMultiUriRest {
    NvDsRestServer *server;
    guint port;
};

static NvDsServerStatusCode code_from_http(guint http)
{
    switch (http) {
        case 200:
            return StatusOk;
        case 400:
            return StatusBadRequest;
        default:
            return StatusInternalServerError;
    }
}

static void stream_cb(GstElement *bin, NvDsServerStreamInfo *info)
{
    const gchar *log = NULL;
    bool is_add = info->value_change.find("add") != std::string::npos ||
                  info->value_change.find("streaming") != std::string::npos;
    guint http;

    if (info->uri.find("/api/v1/") == std::string::npos)
        return;
    http = gst_nv_multi_uri_src_bin_rest_stream(
        bin, info->value_change.c_str(), info->value_camera_url.c_str(),
        info->value_camera_id.c_str(), info->value_camera_name.c_str(), &log);
    info->stream_log = log ? log : "";
    info->err_info.code = code_from_http(http);
    if (http == 200)
        info->status = is_add ? STREAM_ADD_SUCCESS : STREAM_REMOVE_SUCCESS;
    else
        info->status = is_add ? STREAM_ADD_FAIL : STREAM_REMOVE_FAIL;
}

static const char *yes_no(bool v)
{
    return v ? "YES" : "NO";
}

/* s_get_request_api_impl */
static void get_request_cb(GstElement *bin, NvDsServerGetRequestInfo *info)
{
    GstState st = gst_nv_multi_uri_src_bin_rest_state(bin);
    bool up = st == GST_STATE_PLAYING || st == GST_STATE_PAUSED;

    switch (info->get_request_flag) {
        case GET_LIVE_STREAM_INFO: {
            GList *list = gst_nv_multi_uri_src_bin_rest_sources(bin);
            Json::Value root(Json::objectValue);
            Json::Value arr(Json::arrayValue);

            root["stream-count"] = (Json::UInt)g_list_length(list);
            for (GList *l = list; l; l = l->next) {
                const GstNvMultiUriSourceInfo *si = (const GstNvMultiUriSourceInfo *)l->data;
                Json::Value s(Json::objectValue);
                s["source_id"] = (Json::UInt)si->source_id;
                s["camera_id"] = std::string(si->sensor_id ? si->sensor_id : "");
                s["camera_name"] = std::string(si->sensor_name ? si->sensor_name : "");
                arr.append(s);
            }
            g_list_free_full(list, gst_nv_multi_uri_source_info_free);
            root["stream-info"] = arr;
            info->stream_info = root;
            info->status = GET_LIVE_STREAM_INFO_SUCCESS;
            info->err_info.code = StatusOk;
            info->get_request_log = "GET_LIVE_STREAM_INFO_SUCCESS";
            break;
        }
        case GET_READY_INFO:
            info->stream_info["ds-ready"] = yes_no(up);
            info->status = GET_READY_INFO_SUCCESS;
            info->err_info.code = StatusOk;
            info->get_request_log = "GET_READY_INFO_SUCCESS";
            break;
        case GET_LIVE_INFO:
            info->stream_info["ds-liveness"] = yes_no(st == GST_STATE_PLAYING);
            info->status = GET_LIVE_INFO_SUCCESS;
            info->err_info.code = StatusOk;
            info->get_request_log = "GET_LIVE_INFO_SUCCESS";
            break;
        case GET_STARTUP_INFO:
            info->stream_info["ds-startup"] = yes_no(up);
            info->status = GET_STARTUP_INFO_SUCCESS;
            info->err_info.code = StatusOk;
            info->get_request_log = "GET_STARTUP_INFO_SUCCESS";
            break;
        case GET_METRICS_INFO:
            /* DS reads the shared latency/FPS tables + GPU/CPU stats. */
            info->status = GET_METRICS_INFO_FAIL;
            info->err_info.code = StatusNotImplemented;
            info->get_request_log = "not implemented";
            break;
        default:
            info->status = GET_METADATA_INFO_FAIL;
            info->err_info.code = StatusNotImplemented;
            info->get_request_log = "not implemented";
            break;
    }
}

/* s_appinstance_api_impl + s_force_eos_handle */
static void appinstance_cb(GstElement *bin, NvDsServerAppInstanceInfo *info)
{
    if (info->uri.find("/api/v1/") == std::string::npos)
        return;
    gst_nv_multi_uri_src_bin_rest_force_eos(bin, info->app_quit);
    if (info->appinstance_flag == QUIT_APP) {
        info->status = QUIT_SUCCESS;
        info->err_info.code = StatusOk;
        info->app_log = "QUIT_SUCCESS";
    }
}

/* s_mux_api_impl + set_nvuribin_mux_prop */
static void mux_cb(GstElement *bin, NvDsServerMuxInfo *info)
{
    bool ok = true;

    if (info->uri.find("/api/v1/") == std::string::npos)
        return;
    if (info->mux_flag == BATCHED_PUSH_TIMEOUT) {
        if (g_strcmp0(g_getenv("USE_NEW_NVSTREAMMUX"), "yes") != 0) {
            std::string v = std::to_string(info->batched_push_timeout);
            ok = gst_nv_multi_uri_src_bin_rest_set_mux_prop(bin, "batched-push-timeout", v.c_str());
        }
        info->status = ok ? BATCHED_PUSH_TIMEOUT_UPDATE_SUCCESS : BATCHED_PUSH_TIMEOUT_UPDATE_FAIL;
        info->mux_log = ok ? "BATCHED_PUSH_TIMEOUT_UPDATE_SUCCESS"
                           : "BATCHED_PUSH_TIMEOUT_UPDATE_FAIL, batched-push-timeout value not "
                             "updated";
    }
    else {
        std::string v = std::to_string(info->max_latency);
        ok = gst_nv_multi_uri_src_bin_rest_set_mux_prop(bin, "max-latency", v.c_str());
        info->status = ok ? MAX_LATENCY_UPDATE_SUCCESS : MAX_LATENCY_UPDATE_FAIL;
        info->mux_log = ok ? "MAX_LATENCY_UPDATE_SUCCESS"
                           : "MAX_LATENCY_UPDATE_FAIL, max-latency value not updated";
    }
    info->err_info.code = ok ? StatusOk : StatusInternalServerError;
}

/* s_dec_api_impl + set_nvuribin_dec_prop: nvv4l2decoder props inside the
 * source's nvurisrcbin (and the nvurisrcbin's own property, so a decoder
 * created later picks the value up). */
static void dec_cb(GstElement *bin, NvDsServerDecInfo *info)
{
    const char *prop, *uribin_prop, *name, *fail;
    std::string v;
    bool ok;

    if (info->uri.find("/api/v1/") == std::string::npos)
        return;
    switch (info->dec_flag) {
        case DROP_FRAME_INTERVAL:
            prop = "drop-frame-interval";
            uribin_prop = "drop-frame-interval";
            name = "DROP_FRAME_INTERVAL_UPDATE_SUCCESS";
            fail = "DROP_FRAME_INTERVAL_UPDATE_FAIL, drop-frame-interval not set on decoder";
            v = std::to_string(info->drop_frame_interval);
            break;
        case SKIP_FRAMES:
            prop = "skip-frames";
            uribin_prop = "dec-skip-frames";
            name = "SKIP_FRAMES_UPDATE_SUCCESS";
            fail = "SKIP_FRAMES_UPDATE_FAIL, skip-frame not set on decoder";
            v = std::to_string(info->skip_frames);
            break;
        default:
            prop = "low-latency-mode";
            uribin_prop = "low-latency-mode";
            name = "LOW_LATENCY_MODE_UPDATE_SUCCESS";
            fail = "LOW_LATENCY_MODE_UPDATE_FAIL, low-latency-mode not set on decoder";
            v = info->low_latency_mode ? "true" : "false";
            break;
    }
    ok = gst_nv_multi_uri_src_bin_rest_set_source_prop(
        bin, info->stream_id.c_str(), "nvv4l2decoder", prop, uribin_prop, v.c_str());
    switch (info->dec_flag) {
        case DROP_FRAME_INTERVAL:
            info->status =
                ok ? DROP_FRAME_INTERVAL_UPDATE_SUCCESS : DROP_FRAME_INTERVAL_UPDATE_FAIL;
            break;
        case SKIP_FRAMES:
            info->status = ok ? SKIP_FRAMES_UPDATE_SUCCESS : SKIP_FRAMES_UPDATE_FAIL;
            break;
        default:
            info->status = ok ? LOW_LATENCY_MODE_UPDATE_SUCCESS : LOW_LATENCY_MODE_UPDATE_FAIL;
            break;
    }
    info->dec_log = ok ? name : fail;
    info->err_info.code = ok ? StatusOk : StatusInternalServerError;
}

/* s_conv_api_impl + set_nvuribin_conv_prop: nvvideoconvert inside the
 * source's nvurisrcbin. */
static void conv_cb(GstElement *bin, NvDsServerConvInfo *info)
{
    const char *prop, *name, *fail;
    std::string v;
    bool ok;

    if (info->uri.find("/api/v1/") == std::string::npos)
        return;
    switch (info->conv_flag) {
        case SRC_CROP:
            prop = "src-crop";
            name = "SRC_CROP_UPDATE_SUCCESS";
            fail = "SRC_CROP_UPDATE_FAIL, source-crop update failed";
            v = info->src_crop;
            break;
        case DEST_CROP:
            prop = "dest-crop";
            name = "DEST_CROP_UPDATE_SUCCESS";
            fail = "DEST_CROP_UPDATE_FAIL, dest-crop update failed";
            v = info->dest_crop;
            break;
        case FLIP_METHOD:
            prop = "flip-method";
            name = "FLIP_METHOD_UPDATE_SUCCESS";
            fail = "FLIP_METHOD_UPDATE_FAIL, flip-method update failed";
            v = std::to_string(info->flip_method);
            break;
        default:
            prop = "interpolation-method";
            name = "INTERPOLATION_METHOD_UPDATE_SUCCESS";
            fail = "INTERPOLATION_METHOD_UPDATE_FAIL, interpolation-method update failed";
            v = std::to_string(info->interpolation_method);
            break;
    }
    ok = gst_nv_multi_uri_src_bin_rest_set_source_prop(bin, info->stream_id.c_str(),
                                                       "nvvideoconvert", prop, NULL, v.c_str());
    switch (info->conv_flag) {
        case SRC_CROP:
            info->status = ok ? SRC_CROP_UPDATE_SUCCESS : SRC_CROP_UPDATE_FAIL;
            break;
        case DEST_CROP:
            info->status = ok ? DEST_CROP_UPDATE_SUCCESS : DEST_CROP_UPDATE_FAIL;
            break;
        case FLIP_METHOD:
            info->status = ok ? FLIP_METHOD_UPDATE_SUCCESS : FLIP_METHOD_UPDATE_FAIL;
            break;
        default:
            info->status =
                ok ? INTERPOLATION_METHOD_UPDATE_SUCCESS : INTERPOLATION_METHOD_UPDATE_FAIL;
            break;
    }
    info->conv_log = ok ? name : fail;
    info->err_info.code = ok ? StatusOk : StatusInternalServerError;
}

/* find_source: DS std::stoi()s stream_id; a non-number is just not found. */
static bool has_source(GstElement *bin, const std::string &stream_id)
{
    guint64 id = 0;
    bool found = false;
    GList *list;

    if (!g_ascii_string_to_unsigned(stream_id.c_str(), 10, 0, G_MAXUINT, &id, NULL))
        return false;
    list = gst_nv_multi_uri_src_bin_rest_sources(bin);
    for (GList *l = list; l && !found; l = l->next)
        found = ((const GstNvMultiUriSourceInfo *)l->data)->source_id == (guint)id;
    g_list_free_full(list, gst_nv_multi_uri_source_info_free);
    return found;
}

/* gst_pad_push_event (nvmultiurisrcbin->bin_src_pad, nvevent); takes `ev`. */
static bool push_downstream(GstElement *bin, GstEvent *ev)
{
    GstPad *src = gst_element_get_static_pad(bin, "src");
    bool ok;

    if (!src) {
        gst_event_unref(ev);
        return false;
    }
    ok = gst_pad_push_event(src, ev);
    gst_object_unref(src);
    return ok;
}

/* Common tail of s_infer_api_impl / s_nvtracker_api_impl / s_analytics_api_impl:
 * NULL event -> "creation failed", push refused -> "not pushed", else success.
 * Returns true on success; *log gets the DS text. */
static bool send_event(GstElement *bin, GstEvent *ev, const char *fail, const char *what,
                       const char *success, std::string *log, NvDsServerErrorInfo *err)
{
    if (!ev) {
        *log = std::string(fail) + ", " + what + " event creation failed";
        err->code = StatusInternalServerError;
        return false;
    }
    if (!push_downstream(bin, ev)) {
        *log = std::string(fail) + ", " + what + " event not pushed";
        err->code = StatusInternalServerError;
        return false;
    }
    *log = success;
    err->code = StatusOk;
    return true;
}

/* s_infer_api_impl */
static void infer_cb(GstElement *bin, NvDsServerInferInfo *info)
{
    bool ok;

    if (info->uri.find("/api/v1/") == std::string::npos)
        return;
    if (!has_source(bin, info->stream_id)) {
        info->status = INFER_INTERVAL_UPDATE_FAIL;
        info->err_info.code = StatusInternalServerError;
        info->infer_log = "INFER_INTERVAL_UPDATE_FAIL, Unable to find stream id for infer "
                          "property updation";
        return;
    }
    ok = send_event(
        bin, gst_nvevent_infer_interval_update((gchar *)info->stream_id.c_str(), info->interval),
        "INFER_INTERVAL_UPDATE_FAIL", "nv-infer-interval-update", "INFER_INTERVAL_UPDATE_SUCCESS",
        &info->infer_log, &info->err_info);
    info->status = ok ? INFER_INTERVAL_UPDATE_SUCCESS : INFER_INTERVAL_UPDATE_FAIL;
}

/* s_nvtracker_api_impl */
static void nvtracker_cb(GstElement *bin, NvDsServerNvTrackerInfo *info)
{
    bool ok;

    if (info->uri.find("/api/v1/") == std::string::npos)
        return;
    if (!has_source(bin, info->stream_id)) {
        info->status = NVTRACKER_CONFIG_UPDATE_FAIL;
        info->err_info.code = StatusInternalServerError;
        info->nvTracker_log = "NVTRACKER_CONFIG_UPDATE_FAIL, Unable to find stream id for "
                              "nvTracker property updation";
        return;
    }
    ok = send_event(bin,
                    gst_nvevent_nvtracker_config_update((gchar *)info->stream_id.c_str(),
                                                        (gchar *)info->config_path.c_str()),
                    "NVTRACKER_CONFIG_UPDATE_FAIL", "nv-tracker-config-update",
                    "NVTRACKER_CONFIG_UPDATE_SUCCESS", &info->nvTracker_log, &info->err_info);
    info->status = ok ? NVTRACKER_CONFIG_UPDATE_SUCCESS : NVTRACKER_CONFIG_UPDATE_FAIL;
}

/* s_analytics_api_impl: no stream lookup, the reload is element-wide. */
static void analytics_cb(GstElement *bin, NvDsServerAnalyticsInfo *info)
{
    bool ok;

    if (info->uri.find("/api/v1/") == std::string::npos)
        return;
    ok = send_event(
        bin, gst_nvevent_analytics_reload_config_update((gchar *)info->config_file_path.c_str()),
        "RELOAD_CONFIG_UPDATE_FAIL", "analytics-config-update", "RELOAD_CONFIG_UPDATE_SUCCESS",
        &info->analytics_log, &info->err_info);
    info->status = ok ? RELOAD_CONFIG_UPDATE_SUCCESS : RELOAD_CONFIG_UPDATE_FAIL;
}

extern "C" GstNvMultiUriRest *gst_nv_multi_uri_rest_start(const gchar *ip, const gchar *port,
                                                          GstElement *bin)
{
    NvDsServerCallbacks cbs{};
    NvDsServerConfig conf{};
    GstNvMultiUriRest *rest;
    NvDsRestServer *srv;

    if (!port || !port[0])
        return NULL;
    cbs.stream_cb = [bin](NvDsServerStreamInfo *i, void *) { stream_cb(bin, i); };
    cbs.get_request_cb = [bin](NvDsServerGetRequestInfo *i, void *) { get_request_cb(bin, i); };
    cbs.appinstance_cb = [bin](NvDsServerAppInstanceInfo *i, void *) { appinstance_cb(bin, i); };
    cbs.mux_cb = [bin](NvDsServerMuxInfo *i, void *) { mux_cb(bin, i); };
    cbs.dec_cb = [bin](NvDsServerDecInfo *i, void *) { dec_cb(bin, i); };
    cbs.conv_cb = [bin](NvDsServerConvInfo *i, void *) { conv_cb(bin, i); };
    cbs.infer_cb = [bin](NvDsServerInferInfo *i, void *) { infer_cb(bin, i); };
    cbs.nvTracker_cb = [bin](NvDsServerNvTrackerInfo *i, void *) { nvtracker_cb(bin, i); };
    cbs.analytics_cb = [bin](NvDsServerAnalyticsInfo *i, void *) { analytics_cb(bin, i); };
    conf.ip = (ip && ip[0]) ? ip : "localhost";
    conf.port = port;
    srv = nvds_rest_server_start(&conf, &cbs, bin);
    if (!srv)
        return NULL;
    rest = g_new0(GstNvMultiUriRest, 1);
    rest->server = srv;
    rest->port = (guint)g_ascii_strtoull(conf.port.c_str(), NULL, 10);
    return rest;
}

extern "C" void gst_nv_multi_uri_rest_stop(GstNvMultiUriRest *rest)
{
    if (!rest)
        return;
    nvds_rest_server_stop(rest->server);
    g_free(rest);
}

extern "C" guint gst_nv_multi_uri_rest_bound_port(const GstNvMultiUriRest *rest)
{
    return rest ? rest->port : 0;
}
