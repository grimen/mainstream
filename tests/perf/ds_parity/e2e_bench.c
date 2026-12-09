/* SPDX-License-Identifier: Apache-2.0 */
/* Public GStreamer/DeepStream API measurement; no vendor implementation inputs. */
#define _GNU_SOURCE
#include "latency_state.h"
#include "gstnvdsmeta.h"
#include "nvdsmeta_schema.h"
#include "nvbufsurface.h"
#include <dlfcn.h>
#include <inttypes.h>
#include <stdio.h>
#include <gst/gst.h>

#ifdef PARITY_BUFFER_DIAGNOSTIC
#include "buffer_stats.h"
static BufferStats resource_buffers;
static gint64 resource_last_sample;
static GstPadProbeReturn resource_buffer_probe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (buffer)
        buffer_stats_note(&resource_buffers, buffer, GPOINTER_TO_UINT(data));
    return GST_PAD_PROBE_OK;
}
static gboolean resource_attach_pad(GstElement *pipeline, const char *element_name,
                                    const char *pad_name, unsigned stages)
{
    GstElement *element = gst_bin_get_by_name(GST_BIN(pipeline), element_name);
    GstPad *pad = element ? gst_element_get_static_pad(element, pad_name) : NULL;
    gst_clear_object(&element);
    if (!pad)
        return FALSE;
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, resource_buffer_probe,
                      GUINT_TO_POINTER(stages), NULL);
    gst_object_unref(pad);
    return TRUE;
}
#endif

typedef struct Bench Bench;
typedef struct {
    Bench *bench;
    unsigned id;
    gint eos_sent;
    gint64 next_due;
    guint64 last_emitted;
    gint64 last_service_us, max_gap_us;
} Source;

struct Bench {
    GstElement *pipeline;
    GMainLoop *loop;
    GMutex lock;
    LatencyState latency;
    Source source[LATENCY_MAX_SOURCES];
    NvDsBatchMeta *(*batch_meta)(GstBuffer *);
    void *meta_module;
    unsigned sources, seconds, discard;
    double fps;
    gint stopping;
    gint64 initialized_us, started_us, measured_us, end_us, last_tick, stop_us;
    guint64 objects, payloads, invalid_meta, eos_count, batches;
    guint64 input_frames, device_input_frames;
    gboolean amd;
    gint failed;
};

static GstPadProbeReturn input_probe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    Bench *b = data;
    if (!b->amd)
        return GST_PAD_PROBE_OK;
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    GstMapInfo map = GST_MAP_INFO_INIT;
    if (!buffer || !gst_buffer_map(buffer, &map, GST_MAP_READ)) {
        g_atomic_int_set(&b->failed, 1);
        return GST_PAD_PROBE_OK;
    }
    g_mutex_lock(&b->lock);
    if (map.size < sizeof(NvBufSurface)) {
        g_atomic_int_set(&b->failed, 1);
    }
    else {
        const NvBufSurface *surface = (const NvBufSurface *)map.data;
        if (!surface->numFilled || surface->numFilled > surface->batchSize) {
            g_atomic_int_set(&b->failed, 1);
        }
        else {
            b->input_frames += surface->numFilled;
            if (surface->memType == NVBUF_MEM_CUDA_DEVICE && surface->gpuId == 0)
                b->device_input_frames += surface->numFilled;
        }
    }
    g_mutex_unlock(&b->lock);
    gst_buffer_unmap(buffer, &map);
    return GST_PAD_PROBE_OK;
}

static int plugin_counter(const char *factory_name, const char *entry, guint64 *result)
{
    GstElementFactory *factory = gst_element_factory_find(factory_name);
    GstPlugin *plugin = factory ? gst_plugin_feature_get_plugin(GST_PLUGIN_FEATURE(factory)) : NULL;
    const gchar *file = plugin ? gst_plugin_get_filename(plugin) : NULL;
    void *module = file ? dlopen(file, RTLD_NOW | RTLD_LOCAL) : NULL;
    guint64 (*counter)(void) = module ? (guint64 (*)(void))dlsym(module, entry) : NULL;
    if (counter)
        *result = counter();
    if (module)
        dlclose(module);
    if (plugin)
        gst_object_unref(plugin);
    if (factory)
        gst_object_unref(factory);
    return counter != NULL;
}

static GstPadProbeReturn source_probe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    Source *source = data;
    Bench *b = source->bench;
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buffer)
        return GST_PAD_PROBE_OK;
    gint64 now = g_get_monotonic_time();
    if (b->fps > 0) {
        if (source->next_due > now)
            g_usleep((gulong)(source->next_due - now));
        now = g_get_monotonic_time();
        gint64 period = (gint64)(G_USEC_PER_SEC / b->fps);
        source->next_due = MAX(source->next_due + period, now);
    }
    g_mutex_lock(&b->lock);
    if (!b->started_us) {
        b->started_us = b->last_tick = now;
        b->measured_us = now + (gint64)b->discard * G_USEC_PER_SEC;
        b->end_us = b->measured_us + (gint64)b->seconds * G_USEC_PER_SEC;
    }
    if (now >= b->end_us)
        g_atomic_int_set(&b->stopping, 1);
    gboolean stopping = g_atomic_int_get(&b->stopping);
    if (!stopping &&
        !latency_offer(&b->latency, source->id, GST_BUFFER_PTS(buffer), now, now >= b->measured_us))
        g_atomic_int_set(&b->failed, 1);
    g_mutex_unlock(&b->lock);
    if (stopping) {
        if (g_atomic_int_compare_and_exchange(&source->eos_sent, 0, 1))
            gst_pad_push_event(pad, gst_event_new_eos());
        return GST_PAD_PROBE_DROP;
    }
    return GST_PAD_PROBE_OK;
}

static void check_payloads(Bench *b, NvDsUserMetaList *list)
{
    for (NvDsUserMetaList *item = list; item; item = item->next) {
        NvDsUserMeta *user = item->data;
        if (!user || user->base_meta.meta_type != NVDS_PAYLOAD_META)
            continue;
        NvDsPayload *payload = user->user_meta_data;
        size_t bytes = payload ? payload->payloadSize : 0;
        const char *text = payload ? payload->payload : NULL;
        if (text && bytes && text[bytes - 1] == '\0')
            bytes--;
        while (text && bytes && g_ascii_isspace(text[bytes - 1]))
            bytes--;
        if (!text || bytes < 2 || text[0] != '{' || text[bytes - 1] != '}' ||
            !g_utf8_validate(text, (gssize)bytes, NULL))
            b->invalid_meta++;
        b->payloads++;
    }
}

static GstPadProbeReturn metadata_probe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    Bench *b = data;
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buffer)
        return GST_PAD_PROBE_OK;
    NvDsBatchMeta *batch = b->batch_meta(buffer);
    if (g_getenv("PARITY_E2E_TRACE") && b->batches < 2)
        g_printerr("e2e probe: batch=%p\n", (void *)batch);
    g_mutex_lock(&b->lock);
    b->batches++;
    if (!batch || !batch->frame_meta_list) {
        b->invalid_meta++;
        g_mutex_unlock(&b->lock);
        return GST_PAD_PROBE_OK;
    }
    check_payloads(b, batch->batch_user_meta_list);
    guint frames = 0;
    for (NvDsFrameMetaList *item = batch->frame_meta_list; item; item = item->next) {
        NvDsFrameMeta *frame = item->data;
        if (!frame) {
            b->invalid_meta++;
            continue;
        }
        frames++;
        check_payloads(b, frame->frame_user_meta_list);
        for (NvDsObjectMetaList *obj = frame->obj_meta_list; obj; obj = obj->next) {
            NvDsObjectMeta *object = obj->data;
            if (!object || object->class_id < 0 || object->class_id >= 80 ||
                !isfinite(object->confidence) || object->confidence < -0.10001f ||
                object->confidence > 1.00001f || !isfinite(object->rect_params.left) ||
                !isfinite(object->rect_params.top) || !isfinite(object->rect_params.width) ||
                !isfinite(object->rect_params.height) || object->rect_params.width <= 0 ||
                object->rect_params.height <= 0)
                b->invalid_meta++;
            b->objects++;
        }
    }
    if (frames != batch->num_frames_in_batch)
        b->invalid_meta++;
    gint64 emitted = g_get_monotonic_time();
    if (b->fps == 0 && !b->started_us) {
        b->started_us = b->last_tick = emitted;
        b->measured_us = emitted + (gint64)b->discard * G_USEC_PER_SEC;
        b->end_us = b->measured_us + (gint64)b->seconds * G_USEC_PER_SEC;
    }
    for (NvDsFrameMetaList *item = batch->frame_meta_list; item; item = item->next) {
        NvDsFrameMeta *frame = item->data;
        if (!frame)
            continue;
        gboolean measured = emitted >= b->measured_us && emitted < b->end_us;
        if (frame->source_id < b->sources && measured) {
            Source *s = &b->source[frame->source_id];
            s->max_gap_us = MAX(s->max_gap_us, emitted - MAX(s->last_service_us, b->measured_us));
            s->last_service_us = emitted;
        }
        int ok = b->fps > 0 ? latency_emit(&b->latency, frame->source_id, frame->buf_pts, emitted)
                            : latency_observe_unpaced(&b->latency, frame->source_id, frame->buf_pts,
                                                      emitted, measured);
        if (!ok)
            g_atomic_int_set(&b->failed, 1);
    }
    g_mutex_unlock(&b->lock);
    return GST_PAD_PROBE_OK;
}

static gboolean message(GstBus *bus, GstMessage *msg, gpointer data)
{
    (void)bus;
    Bench *b = data;
    if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *error = NULL;
        gchar *debug = NULL;
        gst_message_parse_error(msg, &error, &debug);
        g_printerr("e2e error: %s (%s)\n", error->message, debug ? debug : "");
        g_clear_error(&error);
        g_free(debug);
        g_atomic_int_set(&b->failed, 1);
        g_main_loop_quit(b->loop);
    }
    else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS) {
        b->eos_count++;
        if (g_atomic_int_get(&b->stopping)) {
            g_main_loop_quit(b->loop);
        }
        else {
            g_mutex_lock(&b->lock);
            int drained = latency_restart(&b->latency);
            g_mutex_unlock(&b->lock);
            if (!drained ||
                !gst_element_seek_simple(b->pipeline, GST_FORMAT_TIME,
                                         GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT, 0)) {
                g_printerr("e2e error: incomplete metadata at EOS or loop seek failed\n");
                g_atomic_int_set(&b->failed, 1);
                g_main_loop_quit(b->loop);
            }
        }
    }
    return G_SOURCE_CONTINUE;
}

static gboolean sample(gpointer data)
{
    Bench *b = data;
    gint64 now = g_get_monotonic_time();
#ifdef PARITY_BUFFER_DIAGNOSTIC
    if (now - resource_last_sample >= G_USEC_PER_SEC) {
        buffer_stats_emit(&resource_buffers, stdout, FALSE);
        resource_last_sample = now;
    }
#endif
    g_mutex_lock(&b->lock);
    if (!b->started_us) {
        if (now - b->initialized_us > 60 * G_USEC_PER_SEC) {
            g_atomic_int_set(&b->failed, 1);
            g_main_loop_quit(b->loop);
        }
        g_mutex_unlock(&b->lock);
        return G_SOURCE_CONTINUE;
    }
    double interval = (now - b->last_tick) / 1e6;
    if (interval > 0.9) {
        g_print("**PERF:  ");
        for (unsigned i = 0; i < b->sources; i++) {
            guint64 emitted = b->latency.sources[i].emitted;
            g_print("%.3f (%.3f)\t", (emitted - b->source[i].last_emitted) / interval,
                    emitted * 1e6 / (now - b->started_us));
            b->source[i].last_emitted = emitted;
        }
        g_print("\n");
        b->last_tick = now;
    }
    if (now >= b->end_us)
        g_atomic_int_set(&b->stopping, 1);
    if (b->fps == 0 && g_atomic_int_get(&b->stopping)) {
        g_main_loop_quit(b->loop);
        g_mutex_unlock(&b->lock);
        return G_SOURCE_CONTINUE;
    }
    if (g_atomic_int_get(&b->stopping)) {
        if (!b->stop_us)
            b->stop_us = now;
        if (now - b->stop_us > 10 * G_USEC_PER_SEC) {
            g_atomic_int_set(&b->failed, 1);
            g_printerr("e2e error: metadata drain timed out\n");
            g_main_loop_quit(b->loop);
        }
    }
    g_mutex_unlock(&b->lock);
    return G_SOURCE_CONTINUE;
}

static int find_meta_api(Bench *b)
{
    GstElementFactory *factory = gst_element_factory_find("nvstreammux");
    GstPlugin *plugin = factory ? gst_plugin_feature_get_plugin(GST_PLUGIN_FEATURE(factory)) : NULL;
    const gchar *file = plugin ? gst_plugin_get_filename(plugin) : NULL;
    b->meta_module = file ? dlopen(file, RTLD_NOW | RTLD_LOCAL) : NULL;
    if (b->meta_module)
        b->batch_meta = (NvDsBatchMeta * (*)(GstBuffer *))
            dlsym(b->meta_module, "gst_buffer_get_nvds_batch_meta");
    if (plugin)
        gst_object_unref(plugin);
    if (factory)
        gst_object_unref(factory);
    return b->batch_meta != NULL;
}

int main(int argc, char **argv)
{
#ifdef PARITY_BUFFER_DIAGNOSTIC
    if (argc != 13 || strcmp(argv[12], "--resource-diagnostic")) {
        g_printerr("buffer observer build requires explicit --resource-diagnostic\n");
        return 2;
    }
    argv[--argc] = NULL;
    buffer_stats_init(&resource_buffers);
#endif
    gst_init(&argc, &argv);
    if (argc != 12) {
        g_printerr("usage: %s amd|nvidia CLIP PGIE SOURCES BATCH TRACKER_0_OR_1 FPS_0_UNPACED "
                   "SECONDS DISCARD CSV MSGCONFIG\n",
                   argv[0]);
        return 2;
    }
    gboolean amd = !strcmp(argv[1], "amd");
    Bench b = {0};
    b.amd = amd;
    b.sources = (unsigned)g_ascii_strtoull(argv[4], NULL, 10);
    unsigned batch = (unsigned)g_ascii_strtoull(argv[5], NULL, 10);
    gboolean tracker = !strcmp(argv[6], "1");
    b.fps = g_ascii_strtod(argv[7], NULL);
    b.seconds = (unsigned)g_ascii_strtoull(argv[8], NULL, 10);
    b.discard = (unsigned)g_ascii_strtoull(argv[9], NULL, 10);
    if ((!amd && strcmp(argv[1], "nvidia")) || !g_file_test(argv[11], G_FILE_TEST_IS_REGULAR) ||
        !batch || batch > 16 || (!tracker && strcmp(argv[6], "0")) || !isfinite(b.fps) ||
        b.fps < 0 || b.fps > 2000 || !b.seconds || b.seconds > 3600 || b.discard > 300 ||
        !latency_init(&b.latency, b.sources, LATENCY_MAX_RECORDS))
        return 2;
    /* Fault in the bounded observation store before warm-up. Its lazy pages must
     * not masquerade as runtime RSS growth during the measured window. */
    volatile unsigned char *pages = (volatile unsigned char *)b.latency.records;
    for (size_t offset = 0; offset < b.latency.record_capacity * sizeof(LatencyRecord);
         offset += 4096)
        pages[offset] = 0;
    gchar *clip = g_strescape(argv[2], NULL), *pgie = g_strescape(argv[3], NULL);
    GString *graph = g_string_new(NULL);
    g_string_append_printf(
        graph,
        "nvstreammux name=mux batch-size=%u width=1920 height=1080 live-source=false "
        "batched-push-timeout=33333 ! nvinfer name=infer config-file-path=\"%s\" ! ",
        batch, pgie);
    if (tracker) {
        g_string_append(graph, "nvtracker tracker-width=960 tracker-height=544 gpu-id=0 ");
        if (!amd)
            g_string_append(
                graph,
                "ll-lib-file=/opt/nvidia/deepstream/deepstream/lib/libnvds_nvmultiobjecttracker.so "
                "ll-config-file=/opt/nvidia/deepstream/deepstream/samples/configs/deepstream-app/"
                "config_tracker_IOU.yml ");
        g_string_append(graph, "! ");
    }
    g_string_append(graph,
                    g_getenv("PARITY_E2E_NO_MSGCONV")
                        ? "identity name=conv ! "
                        : "nvmsgconv name=conv payload-type=1 msg2p-newapi=true frame-interval=1 ");
    if (!g_getenv("PARITY_E2E_NO_MSGCONV")) {
        if (strcmp(argv[11], "-")) {
            gchar *config = g_strescape(argv[11], NULL);
            g_string_append_printf(graph, "config=\"%s\" ", config);
            g_free(config);
        }
        g_string_append(graph, "! ");
    }
    g_string_append(graph, "fakesink name=meta sync=false async=false ");
    for (unsigned i = 0; i < b.sources; i++) {
        if (b.fps == 0) {
            gchar *uri = gst_filename_to_uri(argv[2], NULL);
            gchar *escaped_uri = uri ? g_strescape(uri, NULL) : NULL;
            if (!escaped_uri)
                return 2;
            g_string_append_printf(
                graph,
                "nvurisrcbin name=source%u uri=\"%s\" file-loop=true ! "
                "nvvideoconvert nvbuf-memory-type=2 ! video/x-raw(memory:NVMM),format=NV12 ! "
                "queue max-size-buffers=2 max-size-bytes=0 max-size-time=0 ! mux.sink_%u ",
                i, escaped_uri, i);
            g_free(escaped_uri);
            g_free(uri);
            continue;
        }
        g_string_append_printf(
            graph,
            "filesrc location=\"%s\" ! qtdemux ! h264parse ! video/x-h264,alignment=au ! identity "
            "name=source%u ! nvv4l2decoder %s ! nvvideoconvert nvbuf-memory-type=2 ! "
            "video/x-raw(memory:NVMM),format=NV12 ! queue max-size-buffers=2 max-size-bytes=0 "
            "max-size-time=0 ! mux.sink_%u ",
            clip, i, amd ? "va-memory=true" : "", i);
    }
    g_print("GRAPH %s\n", graph->str);
    GError *error = NULL;
    b.pipeline = gst_parse_launch(graph->str, &error);
    g_string_free(graph, TRUE);
    g_free(clip);
    g_free(pgie);
    if (error || !b.pipeline || !find_meta_api(&b)) {
        g_printerr("e2e setup failed: %s\n", error ? error->message : "metadata API unavailable");
        g_clear_error(&error);
        gst_clear_object(&b.pipeline);
        latency_destroy(&b.latency);
        return 1;
    }
    g_mutex_init(&b.lock);
    b.loop = g_main_loop_new(NULL, FALSE);
#ifdef PARITY_BUFFER_DIAGNOSTIC
    for (unsigned source = 0; source < b.sources; source++) {
        gchar *name = g_strdup_printf("sink_%u", source);
        if (!resource_attach_pad(b.pipeline, "mux", name, BUFFER_STAGE_SOURCE))
            g_atomic_int_set(&b.failed, 1);
        g_free(name);
    }
    if (!resource_attach_pad(b.pipeline, "mux", "src", BUFFER_STAGE_MUX) ||
        !resource_attach_pad(b.pipeline, "infer", "src", BUFFER_STAGE_INFER) ||
        !resource_attach_pad(b.pipeline, "meta", "sink", BUFFER_STAGE_SINK))
        g_atomic_int_set(&b.failed, 1);
#endif
    GstElement *infer = gst_bin_get_by_name(GST_BIN(b.pipeline), "infer");
    GstPad *infer_pad = infer ? gst_element_get_static_pad(infer, "sink") : NULL;
    gst_clear_object(&infer);
    if (infer_pad) {
        gst_pad_add_probe(infer_pad, GST_PAD_PROBE_TYPE_BUFFER, input_probe, &b, NULL);
        gst_object_unref(infer_pad);
    }
    else
        g_atomic_int_set(&b.failed, 1);
    for (unsigned i = 0; i < b.sources; i++) {
        b.source[i].bench = &b;
        b.source[i].id = i;
        if (b.fps == 0)
            continue;
        gchar *name = g_strdup_printf("source%u", i);
        GstElement *element = gst_bin_get_by_name(GST_BIN(b.pipeline), name);
        GstPad *pad = element ? gst_element_get_static_pad(element, "src") : NULL;
        g_free(name);
        gst_clear_object(&element);
        if (!pad) {
            g_atomic_int_set(&b.failed, 1);
            break;
        }
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, source_probe, &b.source[i], NULL);
        gst_object_unref(pad);
    }
    GstElement *sink = gst_bin_get_by_name(GST_BIN(b.pipeline), "meta");
    GstPad *pad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    gst_clear_object(&sink);
    if (pad) {
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, metadata_probe, &b, NULL);
        gst_object_unref(pad);
    }
    else
        g_atomic_int_set(&b.failed, 1);
    GstBus *bus = gst_element_get_bus(b.pipeline);
    guint bus_watch = gst_bus_add_watch(bus, message, &b);
    gst_object_unref(bus);
    guint timer = g_timeout_add(100, sample, &b);
    b.initialized_us = g_get_monotonic_time();
    if (!g_atomic_int_get(&b.failed) &&
        gst_element_set_state(b.pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE)
        g_main_loop_run(b.loop);
    else
        g_atomic_int_set(&b.failed, 1);
    gst_element_set_state(b.pipeline, GST_STATE_NULL);
    gint64 stopped_us = g_get_monotonic_time();
    guint64 compositions = 0, imports = 0, bridges = 0;
    double zero_copy = NAN;
    if (amd && plugin_counter("nvstreammux", "gst_nv_mux_hip_compose_gpu0_count", &compositions) &&
        plugin_counter("nvvideoconvert", "gst_nv_convert_va_direct_import_count", &imports) &&
        plugin_counter("nvvideoconvert", "gst_nv_convert_va_host_bridge_count", &bridges) &&
        b.input_frames && imports + bridges)
        zero_copy = MIN(1., MIN(b.device_input_frames / (double)b.input_frames,
                                MIN(compositions / (double)b.input_frames,
                                    imports / (double)(imports + bridges))));
    g_source_remove(timer);
    g_source_remove(bus_watch);
    gst_object_unref(b.pipeline);
    if (b.meta_module)
        dlclose(b.meta_module);
#ifdef PARITY_BUFFER_DIAGNOSTIC
    buffer_stats_emit(&resource_buffers, stdout, TRUE);
#endif
    FILE *csv = fopen(argv[10], "w");
    if (csv) {
        fprintf(csv, "source,pts,started_us,ended_us,latency_us\n");
        for (size_t i = 0; i < b.latency.record_count; i++) {
            LatencyRecord *r = &b.latency.records[i];
            if (r->started_us < 0)
                fprintf(csv, "%u,%" PRIu64 ",,%" PRId64 ",\n", r->source, r->pts, r->ended_us);
            else
                fprintf(csv, "%u,%" PRIu64 ",%" PRId64 ",%" PRId64 ",%" PRId64 "\n", r->source,
                        r->pts, r->started_us, r->ended_us, r->ended_us - r->started_us);
        }
        if (fclose(csv))
            g_atomic_int_set(&b.failed, 1);
    }
    else
        g_atomic_int_set(&b.failed, 1);
    gboolean complete = !g_atomic_int_get(&b.failed) && !b.invalid_meta && b.objects &&
                        b.payloads && g_atomic_int_get(&b.stopping) && !b.latency.errors &&
                        (b.fps > 0 ? latency_complete(&b.latency) : b.latency.record_count > 0);
    for (unsigned i = 0; i < b.sources; i++) {
        Source *s = &b.source[i];
        s->max_gap_us = MAX(s->max_gap_us, b.end_us - MAX(s->last_service_us, b.measured_us));
        if (!b.latency.sources[i].measured_emitted || s->max_gap_us > 30 * G_USEC_PER_SEC)
            complete = FALSE;
        if (b.fps > 0 && b.latency.sources[i].measured_offered / (double)b.seconds < 0.95 * b.fps)
            complete = FALSE;
    }
    double p50 = latency_percentile(&b.latency, 0.50), p99 = latency_percentile(&b.latency, 0.99);
    gchar p50_text[G_ASCII_DTOSTR_BUF_SIZE], p99_text[G_ASCII_DTOSTR_BUF_SIZE];
    g_print("RESULT "
            "{\"status\":\"%s\",\"sources\":%u,\"measured_seconds\":%u,\"offered_fps_per_source\":%"
            ".6f,\"measured_frames\":%zu,\"pending_frames\":%zu,\"identity_errors\":%" PRIu64
            ",\"objects\":%" G_GUINT64_FORMAT ",\"payloads\":%" G_GUINT64_FORMAT
            ",\"invalid_metadata\":%" G_GUINT64_FORMAT ",\"eos_count\":%" G_GUINT64_FORMAT
            ",\"pipeline_fps\":%.6f,\"pipeline_latency_p50_us\":%s,\"pipeline_latency_p99_us\":%s,"
            "\"source_rates\":[",
            complete ? "complete" : "incomplete", b.sources, b.seconds, b.fps,
            b.latency.record_count, b.latency.pending_count, b.latency.errors, b.objects,
            b.payloads, b.invalid_meta, b.eos_count, b.latency.record_count / (double)b.seconds,
            isfinite(p50) ? g_ascii_dtostr(p50_text, sizeof p50_text, p50) : "null",
            isfinite(p99) ? g_ascii_dtostr(p99_text, sizeof p99_text, p99) : "null");
    for (unsigned i = 0; i < b.sources; i++)
        g_print("%s%.6f", i ? "," : "", b.latency.sources[i].measured_emitted / (double)b.seconds);
    gchar zero_text[G_ASCII_DTOSTR_BUF_SIZE];
    g_print("],\"measurement_started_us\":%" G_GINT64_FORMAT
            ",\"measurement_ended_us\":%" G_GINT64_FORMAT ",\"stopped_us\":%" G_GINT64_FORMAT
            ",\"source_max_gap_ms\":[",
            b.measured_us, b.end_us, stopped_us);
    for (unsigned i = 0; i < b.sources; i++)
        g_print("%s%.3f", i ? "," : "", b.source[i].max_gap_us / 1000.);
    g_print("],\"device_input_frames\":%" G_GUINT64_FORMAT ",\"input_frames\":%" G_GUINT64_FORMAT
            ",\"hip_compositions\":%" G_GUINT64_FORMAT ",\"va_direct_imports\":%" G_GUINT64_FORMAT
            ",\"va_host_bridges\":%" G_GUINT64_FORMAT ",\"zero_copy_ratio\":%s}\n",
            b.device_input_frames, b.input_frames, compositions, imports, bridges,
            isfinite(zero_copy) ? g_ascii_dtostr(zero_text, sizeof zero_text, zero_copy) : "null");
    latency_destroy(&b.latency);
    g_mutex_clear(&b.lock);
    g_main_loop_unref(b.loop);
    return complete ? 0 : 1;
}
