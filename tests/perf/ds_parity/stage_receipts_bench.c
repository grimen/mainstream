/* SPDX-License-Identifier: Apache-2.0 */
/* Finite EOS stage-count diagnostic; no performance measurement. */
#define _GNU_SOURCE
#include "stage_receipts.h"
#include "nvdsmeta_schema.h"
#include <dlfcn.h>
#include <math.h>

typedef struct ReceiptBench {
    StageReceipts counts;
    GstElement *pipeline;
    GMainLoop *loop;
    void *module;
    NvDsBatchMeta *(*batch_meta)(GstBuffer *);
    guint64 objects, payloads;
    gboolean eos, failed;
} ReceiptBench;
typedef struct ReceiptProbe {
    ReceiptBench *bench;
    unsigned stage;
    int source;
    gint caps_recorded;
} ReceiptProbe;

static void payloads(ReceiptBench *b, NvDsUserMetaList *list)
{
    for (NvDsUserMetaList *item = list; item; item = item->next) {
        NvDsUserMeta *user = item->data;
        if (!user || user->base_meta.meta_type != NVDS_PAYLOAD_META)
            continue;
        NvDsPayload *payload = user->user_meta_data;
        const char *text = payload ? payload->payload : NULL;
        size_t bytes = payload ? payload->payloadSize : 0;
        if (text && bytes && !text[bytes - 1])
            bytes--;
        while (text && bytes && g_ascii_isspace(text[bytes - 1]))
            bytes--;
        if (!text || bytes < 2 || text[0] != '{' || text[bytes - 1] != '}' ||
            !g_utf8_validate(text, (gssize)bytes, NULL))
            b->counts.errors++;
        b->payloads++;
    }
}
static void record_buffer(ReceiptProbe *probe, GstBuffer *buffer)
{
    ReceiptBench *b = probe->bench;
    if (probe->stage < 3) {
        stage_receipts_frame(&b->counts, probe->stage, (unsigned)probe->source, buffer);
        return;
    }
    NvDsBatchMeta *batch = b->batch_meta(buffer);
    stage_receipts_batch(&b->counts, probe->stage, batch);
    if (probe->stage != 5 || !batch)
        return;
    g_mutex_lock(&b->counts.lock);
    payloads(b, batch->batch_user_meta_list);
    unsigned seen = 0;
    for (NvDsFrameMetaList *item = batch->frame_meta_list; item && seen++ < 16; item = item->next) {
        NvDsFrameMeta *frame = item->data;
        if (!frame)
            continue;
        payloads(b, frame->frame_user_meta_list);
        for (NvDsObjectMetaList *object_item = frame->obj_meta_list; object_item;
             object_item = object_item->next) {
            NvDsObjectMeta *object = object_item->data;
            if (!object || object->class_id < 0 || object->class_id >= 80 ||
                !isfinite(object->confidence) || object->confidence < -0.10001f ||
                object->confidence > 1.00001f || !isfinite(object->rect_params.left) ||
                !isfinite(object->rect_params.top) || !isfinite(object->rect_params.width) ||
                !isfinite(object->rect_params.height) || object->rect_params.width <= 0 ||
                object->rect_params.height <= 0)
                b->counts.errors++;
            b->objects++;
        }
    }
    g_mutex_unlock(&b->counts.lock);
}
static GstPadProbeReturn observe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    ReceiptProbe *probe = data;
    if (g_atomic_int_compare_and_exchange(&probe->caps_recorded, 0, 1)) {
        GstCaps *caps = gst_pad_get_current_caps(pad);
        gchar *text = caps ? gst_caps_to_string(caps) : NULL;
        g_print("STAGE_CAPS stage=%s source=%d caps=%s\n", receipt_names[probe->stage],
                probe->source, text ? text : "unavailable");
        g_free(text);
        if (caps)
            gst_caps_unref(caps);
    }
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST) {
        GstBufferList *list = GST_PAD_PROBE_INFO_BUFFER_LIST(info);
        if (list)
            for (guint i = 0; i < gst_buffer_list_length(list); i++)
                record_buffer(probe, gst_buffer_list_get(list, i));
    }
    else {
        GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        if (buffer)
            record_buffer(probe, buffer);
    }
    return GST_PAD_PROBE_OK;
}
static gboolean attach(ReceiptBench *b, ReceiptProbe *probe, const char *name, const char *pad_name,
                       unsigned stage, int source)
{
    GstElement *element = gst_bin_get_by_name(GST_BIN(b->pipeline), name);
    GstPad *pad = element ? gst_element_get_static_pad(element, pad_name) : NULL;
    gst_clear_object(&element);
    if (!pad)
        return FALSE;
    *probe = (ReceiptProbe){.bench = b, .stage = stage, .source = source};
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST, observe,
                      probe, NULL);
    gst_object_unref(pad);
    return TRUE;
}
static gboolean bus_message(GstBus *bus, GstMessage *message, gpointer data)
{
    (void)bus;
    ReceiptBench *b = data;
    if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
        GError *error = NULL;
        gchar *debug = NULL;
        gst_message_parse_error(message, &error, &debug);
        g_printerr("stage receipt pipeline error: %s (%s)\n", error ? error->message : "unknown",
                   debug ? debug : "");
        g_clear_error(&error);
        g_free(debug);
        b->failed = TRUE;
        g_main_loop_quit(b->loop);
    }
    else if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS) {
        b->eos = TRUE;
        g_main_loop_quit(b->loop);
    }
    return G_SOURCE_CONTINUE;
}
static gboolean deadline(gpointer data)
{
    ReceiptBench *b = data;
    b->failed = TRUE;
    g_main_loop_quit(b->loop);
    return G_SOURCE_CONTINUE;
}
int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (argc != 9) {
        g_printerr(
            "usage: %s amd|nvidia CLIP PGIE SOURCES BATCH CAPACITY TRACKER_0_OR_1 MSGCONFIG\n",
            argv[0]);
        return 2;
    }
    gboolean amd = !strcmp(argv[1], "amd"), tracker = !strcmp(argv[7], "1");
    unsigned sources = (unsigned)g_ascii_strtoull(argv[4], NULL, 10);
    unsigned batch = (unsigned)g_ascii_strtoull(argv[5], NULL, 10);
    unsigned capacity = (unsigned)g_ascii_strtoull(argv[6], NULL, 10);
    ReceiptBench b = {0};
    if ((!amd && strcmp(argv[1], "nvidia")) || (!tracker && strcmp(argv[7], "0")) || !batch ||
        batch > 16 || !stage_receipts_init(&b.counts, sources, capacity))
        return 2;
    gchar *clip = g_strescape(argv[2], NULL), *pgie = g_strescape(argv[3], NULL),
          *msg = g_strescape(argv[8], NULL);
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
    g_string_append_printf(graph,
                           "nvmsgconv payload-type=1 msg2p-newapi=true frame-interval=1 "
                           "config=\"%s\" ! fakesink name=sink sync=false async=false ",
                           msg);
    for (unsigned source = 0; source < sources; source++)
        g_string_append_printf(
            graph,
            "filesrc location=\"%s\" ! qtdemux ! h264parse ! video/x-h264,alignment=au ! "
            "nvv4l2decoder name=decode%u %s ! identity name=source%u ! nvvideoconvert "
            "name=convert%u nvbuf-memory-type=2 ! video/x-raw(memory:NVMM),format=NV12 ! queue "
            "max-size-buffers=2 max-size-bytes=0 max-size-time=0 ! mux.sink_%u ",
            clip, source, amd ? "va-memory=true" : "", source, source, source);
    g_free(clip);
    g_free(pgie);
    g_free(msg);
    g_print("GRAPH %s\n", graph->str);
    GError *error = NULL;
    b.pipeline = gst_parse_launch(graph->str, &error);
    g_string_free(graph, TRUE);
    if (error || !b.pipeline || !GST_IS_BIN(b.pipeline)) {
        g_printerr("stage receipt setup failed: %s\n", error ? error->message : "pipeline missing");
        return 2;
    }
    GstElementFactory *factory = gst_element_factory_find("nvstreammux");
    GstPlugin *plugin = factory ? gst_plugin_feature_get_plugin(GST_PLUGIN_FEATURE(factory)) : NULL;
    const char *file = plugin ? gst_plugin_get_filename(plugin) : NULL;
    b.module = file ? dlopen(file, RTLD_NOW | RTLD_LOCAL) : NULL;
    b.batch_meta = b.module ? (NvDsBatchMeta * (*)(GstBuffer *))
                                  dlsym(b.module, "gst_buffer_get_nvds_batch_meta")
                            : NULL;
    if (plugin)
        gst_object_unref(plugin);
    if (factory)
        gst_object_unref(factory);
    if (!b.batch_meta)
        return 2;
    ReceiptProbe probes[3 * 16 + 3] = {0};
    unsigned count = 0;
    for (unsigned source = 0; source < sources; source++)
        for (unsigned stage = 0; stage < 3; stage++) {
            gchar *name = g_strdup_printf("%s%u", receipt_names[stage], source);
            gboolean ok = attach(&b, &probes[count++], name, "src", stage, (int)source);
            g_free(name);
            if (!ok)
                return 2;
        }
    for (unsigned stage = 3; stage < 6; stage++)
        if (!attach(&b, &probes[count++], receipt_names[stage], stage == 5 ? "sink" : "src", stage,
                    -1))
            return 2;
    b.loop = g_main_loop_new(NULL, FALSE);
    GstBus *bus = gst_element_get_bus(b.pipeline);
    guint watch = gst_bus_add_watch(bus, bus_message, &b);
    gst_object_unref(bus);
    guint timer = g_timeout_add_seconds(180, deadline, &b);
    if (gst_element_set_state(b.pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        b.failed = TRUE;
    else
        g_main_loop_run(b.loop);
    gst_element_set_state(b.pipeline, GST_STATE_NULL);
    g_source_remove(timer);
    g_source_remove(watch);
    gst_object_unref(b.pipeline);
    g_main_loop_unref(b.loop);
    if (b.module)
        dlclose(b.module);
    if (b.failed || !b.objects || !b.payloads)
        b.counts.errors++;
    stage_receipts_emit(&b.counts, stdout, b.eos, b.objects, b.payloads);
    gboolean complete = b.eos && !b.failed && !b.counts.errors && b.counts.stage[0].frames;
    for (unsigned stage = 1; stage < RECEIPT_STAGES; stage++)
        complete = complete && b.counts.stage[stage].frames == b.counts.stage[0].frames;
    g_mutex_clear(&b.counts.lock);
    return complete ? 0 : 1;
}
