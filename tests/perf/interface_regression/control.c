/* SPDX-License-Identifier: Apache-2.0 */
/* Public control messages/events, independent of codec or tracker execution. */
#include "gst-nvcustomevent.h"
#include "gst-nvdscustomevent.h"
#include "gst-nvdscustommessage.h"
#include <assert.h>
#include <dlfcn.h>
#include <string.h>
static __typeof__(&gst_nvevent_dec_drop_frame_interval_update)
    p_gst_nvevent_dec_drop_frame_interval_update;
static __typeof__(&gst_nvevent_parse_dec_drop_frame_interval_update)
    p_gst_nvevent_parse_dec_drop_frame_interval_update;
static __typeof__(&gst_nvevent_dec_skip_frame_update) p_gst_nvevent_dec_skip_frame_update;
static __typeof__(&gst_nvevent_parse_dec_skip_frame_update)
    p_gst_nvevent_parse_dec_skip_frame_update;
static __typeof__(&gst_nvevent_dec_enable_low_latency_mode)
    p_gst_nvevent_dec_enable_low_latency_mode;
static __typeof__(&gst_nvevent_parse_dec_enable_low_latency_mode)
    p_gst_nvevent_parse_dec_enable_low_latency_mode;
static __typeof__(&gst_nvevent_enc_bitrate_update) p_gst_nvevent_enc_bitrate_update;
static __typeof__(&gst_nvevent_parse_enc_bitrate_update) p_gst_nvevent_parse_enc_bitrate_update;
static __typeof__(&gst_nvevent_enc_force_idr) p_gst_nvevent_enc_force_idr;
static __typeof__(&gst_nvevent_parse_enc_force_idr) p_gst_nvevent_parse_enc_force_idr;
static __typeof__(&gst_nvevent_enc_force_intra) p_gst_nvevent_enc_force_intra;
static __typeof__(&gst_nvevent_parse_enc_force_intra) p_gst_nvevent_parse_enc_force_intra;
static __typeof__(&gst_nvevent_enc_iframeinterval_update) p_gst_nvevent_enc_iframeinterval_update;
static __typeof__(&gst_nvevent_parse_enc_iframeinterval_update)
    p_gst_nvevent_parse_enc_iframeinterval_update;
static __typeof__(&gst_nvevent_osd_process_mode_update) p_gst_nvevent_osd_process_mode_update;
static __typeof__(&gst_nvevent_parse_osd_process_mode_update)
    p_gst_nvevent_parse_osd_process_mode_update;
static __typeof__(&gst_nvevent_new_roi_update) p_gst_nvevent_new_roi_update;
static __typeof__(&gst_nvevent_parse_roi_update) p_gst_nvevent_parse_roi_update;
static __typeof__(&gst_nvmessage_new_stream_add) p_gst_nvmessage_new_stream_add;
static __typeof__(&gst_nvmessage_is_stream_add) p_gst_nvmessage_is_stream_add;
static __typeof__(&gst_nvmessage_parse_stream_add) p_gst_nvmessage_parse_stream_add;
static __typeof__(&gst_nvmessage_parse_fps_stream_add) p_gst_nvmessage_parse_fps_stream_add;
static __typeof__(&gst_nvmessage_new_stream_remove) p_gst_nvmessage_new_stream_remove;
static __typeof__(&gst_nvmessage_is_stream_remove) p_gst_nvmessage_is_stream_remove;
static __typeof__(&gst_nvmessage_parse_stream_remove) p_gst_nvmessage_parse_stream_remove;
static __typeof__(&gst_nvmessage_parse_fps_stream_remove) p_gst_nvmessage_parse_fps_stream_remove;
static __typeof__(&gst_nvmessage_force_pipeline_eos) p_gst_nvmessage_force_pipeline_eos;
static __typeof__(&gst_nvmessage_is_force_pipeline_eos) p_gst_nvmessage_is_force_pipeline_eos;
static __typeof__(&gst_nvmessage_parse_force_pipeline_eos) p_gst_nvmessage_parse_force_pipeline_eos;
static __typeof__(&gst_nvmessage_reconnect_attempt_exceeded)
    p_gst_nvmessage_reconnect_attempt_exceeded;
static __typeof__(&gst_nvmessage_is_reconnect_attempt_exceeded)
    p_gst_nvmessage_is_reconnect_attempt_exceeded;
static __typeof__(&gst_nvmessage_parse_reconnect_attempt_exceeded)
    p_gst_nvmessage_parse_reconnect_attempt_exceeded;
static const char *perf_names[] = {"gst_nvevent_dec_drop_frame_interval_update",
                                   "gst_nvevent_parse_dec_drop_frame_interval_update",
                                   "gst_nvevent_dec_skip_frame_update",
                                   "gst_nvevent_parse_dec_skip_frame_update",
                                   "gst_nvevent_dec_enable_low_latency_mode",
                                   "gst_nvevent_parse_dec_enable_low_latency_mode",
                                   "gst_nvevent_enc_bitrate_update",
                                   "gst_nvevent_parse_enc_bitrate_update",
                                   "gst_nvevent_enc_force_idr",
                                   "gst_nvevent_parse_enc_force_idr",
                                   "gst_nvevent_enc_force_intra",
                                   "gst_nvevent_parse_enc_force_intra",
                                   "gst_nvevent_enc_iframeinterval_update",
                                   "gst_nvevent_parse_enc_iframeinterval_update",
                                   "gst_nvevent_osd_process_mode_update",
                                   "gst_nvevent_parse_osd_process_mode_update",
                                   "gst_nvevent_new_roi_update",
                                   "gst_nvevent_parse_roi_update",
                                   "gst_nvmessage_new_stream_add",
                                   "gst_nvmessage_is_stream_add",
                                   "gst_nvmessage_parse_stream_add",
                                   "gst_nvmessage_parse_fps_stream_add",
                                   "gst_nvmessage_new_stream_remove",
                                   "gst_nvmessage_is_stream_remove",
                                   "gst_nvmessage_parse_stream_remove",
                                   "gst_nvmessage_parse_fps_stream_remove",
                                   "gst_nvmessage_force_pipeline_eos",
                                   "gst_nvmessage_is_force_pipeline_eos",
                                   "gst_nvmessage_parse_force_pipeline_eos",
                                   "gst_nvmessage_reconnect_attempt_exceeded",
                                   "gst_nvmessage_is_reconnect_attempt_exceeded",
                                   "gst_nvmessage_parse_reconnect_attempt_exceeded"};
static const int perf_serial = 0;
struct perf_fixture {
    GstEvent *event;
    GstMessage *message;
    GstObject *owner;
    gchar *stream;
    guint value;
    gint ivalue;
    gboolean ok, force;
    RoiDimension roi, *parsed_roi;
    NvDsSensorInfo sensor, parsed_sensor;
    NvDsFPSSensorInfo fps;
    NvDsRtspAttemptsInfo rtsp, parsed_rtsp;
};
static void perf_prepare(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    gst_init(NULL, NULL);
    p_gst_nvevent_dec_drop_frame_interval_update =
        dlsym(RTLD_DEFAULT, "gst_nvevent_dec_drop_frame_interval_update");
    p_gst_nvevent_parse_dec_drop_frame_interval_update =
        dlsym(RTLD_DEFAULT, "gst_nvevent_parse_dec_drop_frame_interval_update");
    p_gst_nvevent_dec_skip_frame_update = dlsym(RTLD_DEFAULT, "gst_nvevent_dec_skip_frame_update");
    p_gst_nvevent_parse_dec_skip_frame_update =
        dlsym(RTLD_DEFAULT, "gst_nvevent_parse_dec_skip_frame_update");
    p_gst_nvevent_dec_enable_low_latency_mode =
        dlsym(RTLD_DEFAULT, "gst_nvevent_dec_enable_low_latency_mode");
    p_gst_nvevent_parse_dec_enable_low_latency_mode =
        dlsym(RTLD_DEFAULT, "gst_nvevent_parse_dec_enable_low_latency_mode");
    p_gst_nvevent_enc_bitrate_update = dlsym(RTLD_DEFAULT, "gst_nvevent_enc_bitrate_update");
    p_gst_nvevent_parse_enc_bitrate_update =
        dlsym(RTLD_DEFAULT, "gst_nvevent_parse_enc_bitrate_update");
    p_gst_nvevent_enc_force_idr = dlsym(RTLD_DEFAULT, "gst_nvevent_enc_force_idr");
    p_gst_nvevent_parse_enc_force_idr = dlsym(RTLD_DEFAULT, "gst_nvevent_parse_enc_force_idr");
    p_gst_nvevent_enc_force_intra = dlsym(RTLD_DEFAULT, "gst_nvevent_enc_force_intra");
    p_gst_nvevent_parse_enc_force_intra = dlsym(RTLD_DEFAULT, "gst_nvevent_parse_enc_force_intra");
    p_gst_nvevent_enc_iframeinterval_update =
        dlsym(RTLD_DEFAULT, "gst_nvevent_enc_iframeinterval_update");
    p_gst_nvevent_parse_enc_iframeinterval_update =
        dlsym(RTLD_DEFAULT, "gst_nvevent_parse_enc_iframeinterval_update");
    p_gst_nvevent_osd_process_mode_update =
        dlsym(RTLD_DEFAULT, "gst_nvevent_osd_process_mode_update");
    p_gst_nvevent_parse_osd_process_mode_update =
        dlsym(RTLD_DEFAULT, "gst_nvevent_parse_osd_process_mode_update");
    p_gst_nvevent_new_roi_update = dlsym(RTLD_DEFAULT, "gst_nvevent_new_roi_update");
    p_gst_nvevent_parse_roi_update = dlsym(RTLD_DEFAULT, "gst_nvevent_parse_roi_update");
    p_gst_nvmessage_new_stream_add = dlsym(RTLD_DEFAULT, "gst_nvmessage_new_stream_add");
    p_gst_nvmessage_is_stream_add = dlsym(RTLD_DEFAULT, "gst_nvmessage_is_stream_add");
    p_gst_nvmessage_parse_stream_add = dlsym(RTLD_DEFAULT, "gst_nvmessage_parse_stream_add");
    p_gst_nvmessage_parse_fps_stream_add =
        dlsym(RTLD_DEFAULT, "gst_nvmessage_parse_fps_stream_add");
    p_gst_nvmessage_new_stream_remove = dlsym(RTLD_DEFAULT, "gst_nvmessage_new_stream_remove");
    p_gst_nvmessage_is_stream_remove = dlsym(RTLD_DEFAULT, "gst_nvmessage_is_stream_remove");
    p_gst_nvmessage_parse_stream_remove = dlsym(RTLD_DEFAULT, "gst_nvmessage_parse_stream_remove");
    p_gst_nvmessage_parse_fps_stream_remove =
        dlsym(RTLD_DEFAULT, "gst_nvmessage_parse_fps_stream_remove");
    p_gst_nvmessage_force_pipeline_eos = dlsym(RTLD_DEFAULT, "gst_nvmessage_force_pipeline_eos");
    p_gst_nvmessage_is_force_pipeline_eos =
        dlsym(RTLD_DEFAULT, "gst_nvmessage_is_force_pipeline_eos");
    p_gst_nvmessage_parse_force_pipeline_eos =
        dlsym(RTLD_DEFAULT, "gst_nvmessage_parse_force_pipeline_eos");
    p_gst_nvmessage_reconnect_attempt_exceeded =
        dlsym(RTLD_DEFAULT, "gst_nvmessage_reconnect_attempt_exceeded");
    p_gst_nvmessage_is_reconnect_attempt_exceeded =
        dlsym(RTLD_DEFAULT, "gst_nvmessage_is_reconnect_attempt_exceeded");
    p_gst_nvmessage_parse_reconnect_attempt_exceeded =
        dlsym(RTLD_DEFAULT, "gst_nvmessage_parse_reconnect_attempt_exceeded");
}
static GstEvent *create_event(struct perf_fixture *f, size_t k)
{
    switch (k) {
        case 0:
            return p_gst_nvevent_dec_drop_frame_interval_update("cpu-stream", 7);
        case 1:
            return p_gst_nvevent_dec_skip_frame_update("cpu-stream", 7);
        case 2:
            return p_gst_nvevent_dec_enable_low_latency_mode("cpu-stream", 1);
        case 3:
            return p_gst_nvevent_enc_bitrate_update("cpu-stream", 7);
        case 4:
            return p_gst_nvevent_enc_force_idr("cpu-stream", 1);
        case 5:
            return p_gst_nvevent_enc_force_intra("cpu-stream", 1);
        case 6:
            return p_gst_nvevent_enc_iframeinterval_update("cpu-stream", 7);
        case 7:
            return p_gst_nvevent_osd_process_mode_update("cpu-stream", 7);
        case 8:
            return p_gst_nvevent_new_roi_update("cpu-stream", 1, &f->roi);
        default:
            assert(0);
            return NULL;
    }
}
static void parse_event(struct perf_fixture *f, size_t k)
{
    switch (k) {
        case 0:
            p_gst_nvevent_parse_dec_drop_frame_interval_update(f->event, &f->stream, &f->value);
            break;
        case 1:
            p_gst_nvevent_parse_dec_skip_frame_update(f->event, &f->stream, &f->value);
            break;
        case 2:
            p_gst_nvevent_parse_dec_enable_low_latency_mode(f->event, &f->stream, &f->ivalue);
            break;
        case 3:
            p_gst_nvevent_parse_enc_bitrate_update(f->event, &f->stream, &f->value);
            break;
        case 4:
            p_gst_nvevent_parse_enc_force_idr(f->event, &f->stream, &f->ivalue);
            break;
        case 5:
            p_gst_nvevent_parse_enc_force_intra(f->event, &f->stream, &f->ivalue);
            break;
        case 6:
            p_gst_nvevent_parse_enc_iframeinterval_update(f->event, &f->stream, &f->value);
            break;
        case 7:
            p_gst_nvevent_parse_osd_process_mode_update(f->event, &f->stream, &f->value);
            break;
        case 8:
            p_gst_nvevent_parse_roi_update(f->event, &f->stream, &f->value, &f->parsed_roi);
            break;
    }
}
static GstMessage *create_message(struct perf_fixture *f, size_t w)
{
    if (w < 22)
        return p_gst_nvmessage_new_stream_add(f->owner, &f->sensor);
    if (w < 26)
        return p_gst_nvmessage_new_stream_remove(f->owner, &f->sensor);
    if (w < 29)
        return p_gst_nvmessage_force_pipeline_eos(f->owner, TRUE);
    return p_gst_nvmessage_reconnect_attempt_exceeded(f->owner, &f->rtsp);
}
static void perf_setup(struct perf_fixture *f, size_t w)
{
    assert(dlsym(RTLD_DEFAULT, perf_names[w]));
    memset(f, 0, sizeof(*f));
    /* Message source identity needs a GstObject, not a bus and poll pair. */
    f->owner = GST_OBJECT(gst_bin_new(NULL));
    f->sensor = (NvDsSensorInfo){
        .source_id = 7, .uri = "file:///cpu.mp4", .sensor_id = "cpu-id", .sensor_name = "cpu-name"};
    f->rtsp = (NvDsRtspAttemptsInfo){.source_id = 7, .attempt_exceeded = TRUE};
    strcpy(f->roi.roi_id, "cpu-roi");
    f->roi.left = 1;
    f->roi.top = 2;
    f->roi.width = 32;
    f->roi.height = 24;
    if (w < 18) {
        if (w % 2)
            f->event = create_event(f, w / 2);
    }
    else if (w != 18 && w != 22 && w != 26 && w != 29)
        f->message = create_message(f, w);
}
static void perf_invoke(struct perf_fixture *f, size_t w)
{
    if (w < 18) {
        if (w % 2)
            parse_event(f, w / 2);
        else
            f->event = create_event(f, w / 2);
        return;
    }
    switch (w) {
        case 18:
        case 22:
        case 26:
        case 29:
            f->message = create_message(f, w);
            break;
        case 19:
            f->ok = p_gst_nvmessage_is_stream_add(f->message);
            break;
        case 20:
            f->ok = p_gst_nvmessage_parse_stream_add(f->message, &f->parsed_sensor);
            break;
        case 21:
            f->ok = p_gst_nvmessage_parse_fps_stream_add(f->message, &f->fps);
            break;
        case 23:
            f->ok = p_gst_nvmessage_is_stream_remove(f->message);
            break;
        case 24:
            f->ok = p_gst_nvmessage_parse_stream_remove(f->message, &f->parsed_sensor);
            break;
        case 25:
            f->ok = p_gst_nvmessage_parse_fps_stream_remove(f->message, &f->fps);
            break;
        case 27:
            f->ok = p_gst_nvmessage_is_force_pipeline_eos(f->message);
            break;
        case 28:
            f->ok = p_gst_nvmessage_parse_force_pipeline_eos(f->message, &f->force);
            break;
        case 30:
            f->ok = p_gst_nvmessage_is_reconnect_attempt_exceeded(f->message);
            break;
        case 31:
            f->ok = p_gst_nvmessage_parse_reconnect_attempt_exceeded(f->message, &f->parsed_rtsp);
            break;
    }
}
static void perf_check(struct perf_fixture *f, size_t w)
{
    if (w < 18) {
        assert(f->event);
        if (!(w % 2))
            parse_event(f, w / 2);
        assert(f->stream && !strcmp(f->stream, "cpu-stream"));
        size_t k = w / 2;
        if (k == 8) {
            assert(f->value == 1 && f->parsed_roi && !strcmp(f->parsed_roi->roi_id, "cpu-roi") &&
                   f->parsed_roi->left == 1 && f->parsed_roi->top == 2 &&
                   f->parsed_roi->width == 32 && f->parsed_roi->height == 24);
        }
        else if (k == 2 || k == 4 || k == 5)
            assert(f->ivalue == 1);
        else
            assert(f->value == 7);
        return;
    }
    assert(f->message);
    if (w == 19 || w == 23 || w == 27 || w == 30) {
        assert(f->ok);
        return;
    }
    if (w == 18)
        f->ok = p_gst_nvmessage_parse_stream_add(f->message, &f->parsed_sensor);
    if (w == 22)
        f->ok = p_gst_nvmessage_parse_stream_remove(f->message, &f->parsed_sensor);
    if (w == 26)
        f->ok = p_gst_nvmessage_parse_force_pipeline_eos(f->message, &f->force);
    if (w == 29)
        f->ok = p_gst_nvmessage_parse_reconnect_attempt_exceeded(f->message, &f->parsed_rtsp);
    assert(f->ok);
    if (w < 26) {
        guint id;
        const gchar *sensor, *name, *uri;
        if (w == 21 || w == 25) {
            id = f->fps.source_id;
            sensor = f->fps.sensor_id;
            name = f->fps.sensor_name;
            uri = f->fps.uri;
        }
        else {
            id = f->parsed_sensor.source_id;
            sensor = f->parsed_sensor.sensor_id;
            name = f->parsed_sensor.sensor_name;
            uri = f->parsed_sensor.uri;
        }
        assert(id == 7 && sensor && !strcmp(sensor, "cpu-id") && name &&
               !strcmp(name, "cpu-name") && uri && !strcmp(uri, "file:///cpu.mp4"));
    }
    else if (w < 29)
        assert(f->force);
    else
        assert(f->parsed_rtsp.attempt_exceeded && f->parsed_rtsp.source_id == 7);
}
static void perf_cleanup(struct perf_fixture *f, size_t w)
{
    (void)w;
    g_free(f->stream);
    g_free(f->parsed_roi);
    if (f->event)
        gst_event_unref(f->event);
    if (f->message)
        gst_message_unref(f->message);
    gst_object_unref(f->owner);
}
/* Keep dispatch outside short read-only observation loops. */
static void perf_repeat(struct perf_fixture *f, size_t which, unsigned long repeats)
{
    switch (which) {
        case 19:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvmessage_is_stream_add(f->message);
            break;
        case 20:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvmessage_parse_stream_add(f->message, &f->parsed_sensor);
            break;
        case 21:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvmessage_parse_fps_stream_add(f->message, &f->fps);
            break;
        case 23:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvmessage_is_stream_remove(f->message);
            break;
        case 24:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvmessage_parse_stream_remove(f->message, &f->parsed_sensor);
            break;
        case 25:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvmessage_parse_fps_stream_remove(f->message, &f->fps);
            break;
        case 27:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvmessage_is_force_pipeline_eos(f->message);
            break;
        case 28:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvmessage_parse_force_pipeline_eos(f->message, &f->force);
            break;
        case 30:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok = p_gst_nvmessage_is_reconnect_attempt_exceeded(f->message);
            break;
        case 31:
            for (unsigned long r = 0; r < repeats; ++r)
                f->ok =
                    p_gst_nvmessage_parse_reconnect_attempt_exceeded(f->message, &f->parsed_rtsp);
            break;
        default:
            assert(!"not a declared read-only call");
    }
}
#define PERF_REPEAT_INVOKE perf_repeat
#include "bench_driver.h"
