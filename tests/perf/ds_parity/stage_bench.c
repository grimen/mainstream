/* SPDX-License-Identifier: Apache-2.0 */
#include <gst/gst.h>
#include <stdint.h>

typedef struct {
    GstElement *pipeline;
    GMainLoop *loop;
    guint64 buffers, last_buffers, stable_buffers, eos_count;
    guint stable_zero_intervals;
    gint caps_printed;
    gint64 started, last, stable_us;
    guint seconds, discard;
    gboolean repeat, failed;
} StageBench;

static GstPadProbeReturn count_buffers(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    StageBench *bench = data;
    guint count = 0;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        count = 1;
    else if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST)
        count = gst_buffer_list_length(GST_PAD_PROBE_INFO_BUFFER_LIST(info));
    __atomic_fetch_add(&bench->buffers, count, __ATOMIC_RELAXED);
    if (g_atomic_int_compare_and_exchange(&bench->caps_printed, 0, 1)) {
        GstCaps *caps = gst_pad_get_current_caps(pad);
        if (caps) {
            gchar *text = gst_caps_to_string(caps);
            g_print("CAPS %s\n", text);
            g_free(text);
            gst_caps_unref(caps);
        }
    }
    return GST_PAD_PROBE_OK;
}

static gboolean sample(gpointer data)
{
    StageBench *bench = data;
    gint64 now = g_get_monotonic_time();
    guint64 count = __atomic_load_n(&bench->buffers, __ATOMIC_RELAXED);
    gint64 interval = now - bench->last;
    gboolean stable = bench->last - bench->started >= (gint64)bench->discard * G_USEC_PER_SEC;
    if (stable) {
        bench->stable_buffers += count - bench->last_buffers;
        bench->stable_us += interval;
        if (count == bench->last_buffers)
            bench->stable_zero_intervals++;
    }
    g_print("SAMPLE buffers=%" G_GUINT64_FORMAT " seconds=%.6f stable=%d\n",
            count - bench->last_buffers, interval / 1e6, stable);
    bench->last_buffers = count;
    bench->last = now;
    if (now - bench->started >= (gint64)(bench->seconds + bench->discard) * G_USEC_PER_SEC)
        g_main_loop_quit(bench->loop);
    return G_SOURCE_CONTINUE;
}

static gboolean message(GstBus *bus, GstMessage *msg, gpointer data)
{
    (void)bus;
    StageBench *bench = data;
    if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *error = NULL;
        gchar *debug = NULL;
        gst_message_parse_error(msg, &error, &debug);
        g_printerr("stage error: %s (%s)\n", error->message, debug ? debug : "");
        g_clear_error(&error);
        g_free(debug);
        bench->failed = TRUE;
        g_main_loop_quit(bench->loop);
    }
    else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS) {
        bench->eos_count++;
        if (!bench->repeat)
            g_main_loop_quit(bench->loop);
        else if (!gst_element_seek_simple(bench->pipeline, GST_FORMAT_TIME,
                                          GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT, 0)) {
            g_printerr("stage error: loop seek failed\n");
            bench->failed = TRUE;
            g_main_loop_quit(bench->loop);
        }
    }
    return G_SOURCE_CONTINUE;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (argc != 5) {
        g_printerr("usage: %s MEASURED_SECONDS DISCARD_SECONDS LOOP_0_OR_1 PIPELINE\n"
                   "PIPELINE must include identity name=measure at the stage output.\n",
                   argv[0]);
        return 2;
    }
    StageBench bench = {0};
    guint64 seconds = g_ascii_strtoull(argv[1], NULL, 10);
    guint64 discard = g_ascii_strtoull(argv[2], NULL, 10);
    if (seconds < 1 || seconds > 3600 || discard > 300 ||
        (g_strcmp0(argv[3], "0") && g_strcmp0(argv[3], "1")))
        return 2;
    bench.seconds = (guint)seconds;
    bench.discard = (guint)discard;
    bench.repeat = g_strcmp0(argv[3], "1") == 0;
    GError *error = NULL;
    bench.pipeline = gst_parse_launch(argv[4], &error);
    if (error || !bench.pipeline || !GST_IS_BIN(bench.pipeline)) {
        g_printerr("stage setup failed: %s\n", error ? error->message : "expected a pipeline");
        g_clear_error(&error);
        gst_clear_object(&bench.pipeline);
        return 1;
    }
    GstElement *measure = gst_bin_get_by_name(GST_BIN(bench.pipeline), "measure");
    GstPad *pad = measure ? gst_element_get_static_pad(measure, "src") : NULL;
    gst_clear_object(&measure);
    if (!pad) {
        g_printerr("stage setup failed: missing measure source pad\n");
        gst_object_unref(bench.pipeline);
        return 1;
    }
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST,
                      count_buffers, &bench, NULL);
    gst_object_unref(pad);
    bench.loop = g_main_loop_new(NULL, FALSE);
    GstBus *bus = gst_element_get_bus(bench.pipeline);
    guint bus_watch = gst_bus_add_watch(bus, message, &bench);
    gst_object_unref(bus);
    bench.last = bench.started = g_get_monotonic_time();
    guint timer = g_timeout_add(1000, sample, &bench);
    if (gst_element_set_state(bench.pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        bench.failed = TRUE;
    else
        g_main_loop_run(bench.loop);
    gst_element_set_state(bench.pipeline, GST_STATE_NULL);
    g_source_remove(timer);
    g_source_remove(bus_watch);
    gst_object_unref(bench.pipeline);
    g_main_loop_unref(bench.loop);
    gboolean complete = !bench.failed && bench.stable_buffers > 0 && !bench.stable_zero_intervals &&
                        bench.stable_us >= (gint64)bench.seconds * G_USEC_PER_SEC;
    const char *status = bench.failed ? "error" : complete ? "complete" : "incomplete";
    g_print(
        "{\"status\":\"%s\",\"buffers\":%" G_GUINT64_FORMAT ",\"stable_buffers\":%" G_GUINT64_FORMAT
        ",\"stable_seconds\":%.6f,"
        "\"buffers_per_second\":%.6f,\"stable_zero_intervals\":%u,\"eos_count\":%" G_GUINT64_FORMAT
        "}\n",
        status, __atomic_load_n(&bench.buffers, __ATOMIC_RELAXED), bench.stable_buffers,
        bench.stable_us / 1e6, bench.stable_us ? bench.stable_buffers * 1e6 / bench.stable_us : 0.,
        bench.stable_zero_intervals, bench.eos_count);
    return bench.failed ? 1 : complete ? 0 : 2;
}
