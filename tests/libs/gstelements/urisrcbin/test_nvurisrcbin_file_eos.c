/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * #753, written from the issue Done line before the change:
 *   - NVIDIA file-loop defaults FALSE ("Loop file sources after EOS").
 *   - A finite file played through nvurisrcbin with that property left unset
 *     must post EOS, and the decode must be the VA decoder (vah264dec) on
 *     device memory.
 *   - deepstream-ipc-test and deepstream-ipc-test-sr must not force
 *     file-loop FALSE.
 * A missing VA device or encoder is a failure. This test does not SKIP.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/allocators/gstdmabuf.h>
#include <gst/gst.h>

#define NUM_FRAMES 8

static int g_fail;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    int buffers;
    int device_buffers;
    int saw_decoder;
    int va_caps;
    char memory[64];
    char caps[768];
    char device_path[128];
    char longname[256];
} Obs;

static int have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return 0;
    gst_object_unref(f);
    return 1;
}

static int memory_is_device(GstMemory *mem)
{
    GstAllocator *alloc;
    const char *name;

    if (gst_is_dmabuf_memory(mem) || gst_memory_is_type(mem, "VAMemory"))
        return 1;
    alloc = mem->allocator;
    name = alloc ? G_OBJECT_TYPE_NAME(alloc) : "";
    return g_str_has_prefix(name, "GstVa");
}

static GstPadProbeReturn dec_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Obs *obs = user;

    if (info->type & GST_PAD_PROBE_TYPE_BUFFER) {
        GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
        GstMemory *mem;

        obs->buffers++;
        if (buf && gst_buffer_n_memory(buf) > 0) {
            mem = gst_buffer_peek_memory(buf, 0);
            if (mem && memory_is_device(mem))
                obs->device_buffers++;
            if (obs->memory[0] == '\0' && mem && mem->allocator)
                g_strlcpy(obs->memory, G_OBJECT_TYPE_NAME(mem->allocator), sizeof obs->memory);
        }
    }
    if (obs->caps[0] == '\0') {
        GstCaps *caps = gst_pad_get_current_caps(pad);
        if (caps && !gst_caps_is_empty(caps)) {
            gchar *text = gst_caps_to_string(caps);
            g_strlcpy(obs->caps, text ? text : "", sizeof obs->caps);
            g_free(text);
            if (strstr(obs->caps, "memory:VAMemory") || strstr(obs->caps, "memory:DMABuf"))
                obs->va_caps = 1;
        }
        if (caps)
            gst_caps_unref(caps);
    }
    return GST_PAD_PROBE_OK;
}

static void on_deep_element(GstBin *bin, GstBin *sub, GstElement *child, gpointer user)
{
    GstElementFactory *factory;
    const char *name;
    GstPad *src;

    (void)bin;
    (void)sub;
    factory = gst_element_get_factory(child);
    name = factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : NULL;
    if (!name || !g_str_has_prefix(name, "vah264dec"))
        return;
    ((Obs *)user)->saw_decoder = 1;
    {
        Obs *obs = user;
        gchar *path = NULL;
        const char *longname =
            gst_element_factory_get_metadata(factory, GST_ELEMENT_METADATA_LONGNAME);

        if (longname)
            g_strlcpy(obs->longname, longname, sizeof obs->longname);
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(child), "device-path"))
            g_object_get(child, "device-path", &path, NULL);
        if (path)
            g_strlcpy(obs->device_path, path, sizeof obs->device_path);
        g_free(path);
    }
    src = gst_element_get_static_pad(child, "src");
    if (!src)
        return;
    gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, dec_probe,
                      user, NULL);
    gst_object_unref(src);
}

/* renderD128 on this box is the RX 7900 XT (Navi 31, PCI 1002:744c). */
static int path_is_7900xt(const char *device_path)
{
    const char *slash;
    const char *node;
    char sysfs[160];
    char id[32];
    FILE *f;

    if (!device_path || device_path[0] == '\0')
        return 0;
    slash = strrchr(device_path, '/');
    node = slash ? slash + 1 : device_path;
    if (!g_str_has_prefix(node, "renderD"))
        return 0;
    g_snprintf(sysfs, sizeof sysfs, "/sys/class/drm/%s/device/device", node);
    f = fopen(sysfs, "r");
    if (!f)
        return 0;
    if (!fgets(id, sizeof id, f))
        id[0] = '\0';
    fclose(f);
    g_strstrip(id);
    return g_ascii_strcasecmp(id, "0x744c") == 0;
}

static int make_clip(const char *path)
{
    gchar *desc;
    GstElement *pipe;
    GstBus *bus;
    GstMessage *msg;
    GError *err = NULL;
    int ok;

    desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                           "video/x-raw,format=NV12,width=160,height=120,framerate=30/1 ! "
                           "x264enc tune=zerolatency speed-preset=ultrafast key-int-max=8 ! "
                           "h264parse ! mp4mux ! filesink location=\"%s\"",
                           NUM_FRAMES, path);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    if (!pipe) {
        fprintf(stderr, "FAIL clip parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 0;
    }
    bus = gst_element_get_bus(pipe);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    msg = gst_bus_timed_pop_filtered(bus, 20 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    ok = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        gst_message_parse_error(msg, &err, NULL);
        fprintf(stderr, "FAIL clip encode: %s\n", err ? err->message : "?");
        g_clear_error(&err);
    }
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    return ok && access(path, R_OK) == 0;
}

/* Returns 1 when the source still forces file-loop FALSE. */
static int source_forces_false(const char *path)
{
    gchar *text = NULL;
    int hit;

    if (!g_file_get_contents(path, &text, NULL, NULL)) {
        fprintf(stderr, "FAIL cannot read %s\n", path);
        g_fail++;
        return 1;
    }
    hit = strstr(text, "\"file-loop\", FALSE") != NULL;
    g_free(text);
    return hit;
}

int main(int argc, char **argv)
{
    gchar *dir = NULL;
    gchar *clip = NULL;
    gchar *uri = NULL;
    gchar *desc = NULL;
    GstElement *pipe = NULL;
    GstElement *src = NULL;
    GstBus *bus = NULL;
    GstMessage *msg = NULL;
    GError *err = NULL;
    Obs obs;
    gboolean loop = TRUE;
    int eos = 0;
    char ipc[512];
    char ipcsr[512];
    int force_ipc;
    int force_sr;

    gst_init(&argc, &argv);
    memset(&obs, 0, sizeof obs);

    if (access("/dev/dri/renderD128", R_OK) != 0) {
        fprintf(stderr, "FAIL VA render node /dev/dri/renderD128 is missing\n");
        return 1;
    }
    if (!have_factory("nvurisrcbin") || !have_factory("nvv4l2decoder") ||
        !have_factory("vah264dec") || !have_factory("x264enc") || !have_factory("h264parse") ||
        !have_factory("mp4mux") || !have_factory("videotestsrc")) {
        fprintf(stderr, "FAIL required factories missing (nvurisrcbin, nvv4l2decoder, vah264dec, "
                        "x264enc, h264parse, mp4mux, videotestsrc)\n");
        return 1;
    }

    dir = g_dir_make_tmp("nvurisrcbin-file-eos-XXXXXX", &err);
    if (!dir) {
        fprintf(stderr, "FAIL tmpdir: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 1;
    }
    clip = g_build_filename(dir, "clip.mp4", NULL);
    if (!make_clip(clip)) {
        fprintf(stderr, "FAIL could not write finite H.264 clip\n");
        g_fail++;
        goto done;
    }
    uri = gst_filename_to_uri(clip, &err);
    if (!uri) {
        fprintf(stderr, "FAIL uri: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        g_fail++;
        goto done;
    }

    /* file-loop is intentionally absent: the NVIDIA property default must stand. */
    desc = g_strdup_printf("nvurisrcbin name=src uri=\"%s\" ! fakesink name=sink sync=false", uri);
    pipe = gst_parse_launch(desc, &err);
    if (!pipe) {
        fprintf(stderr, "FAIL pipeline: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        g_fail++;
        goto done;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    g_object_get(src, "file-loop", &loop, NULL);
    printf("file-loop default=%d\n", loop ? 1 : 0);
    CHECK(loop == FALSE, "file-loop left at NVIDIA default FALSE");

    g_signal_connect(pipe, "deep-element-added", G_CALLBACK(on_deep_element), &obs);
    bus = gst_element_get_bus(pipe);
    if (gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        fprintf(stderr, "FAIL pipeline failed to start\n");
        g_fail++;
        goto done;
    }
    msg = gst_bus_timed_pop_filtered(bus, 20 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &err, &dbg);
        fprintf(stderr, "FAIL pipeline error: %s (%s)\n", err ? err->message : "?", dbg ? dbg : "");
        g_clear_error(&err);
        g_free(dbg);
        g_fail++;
    }
    eos = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
    printf("inner caps=%s\n", obs.caps[0] ? obs.caps : "(none)");
    printf("GPU RX 7900 XT device-path=%s longname=%s\n",
           obs.device_path[0] ? obs.device_path : "(none)",
           obs.longname[0] ? obs.longname : "(none)");
    printf("EOS %s buffers=%d device_buffers=%d memory=%s decoder=%d va_caps=%d\n",
           eos ? "reached" : "missing", obs.buffers, obs.device_buffers,
           obs.memory[0] ? obs.memory : "(none)", obs.saw_decoder, obs.va_caps);
    CHECK(eos, "finite file posts EOS with file-loop at the NVIDIA default");
    CHECK(obs.saw_decoder, "vah264dec decoded the file");
    CHECK(strcmp(obs.device_path, "/dev/dri/renderD128") == 0, "decoder uses renderD128");
    CHECK(path_is_7900xt(obs.device_path), "renderD128 is the RX 7900 XT (pci 744c), not the 780M");
    CHECK(obs.longname[0] && strstr(obs.longname, "7900 XT"), "VA decoder is the RX 7900 XT");
    CHECK(!strstr(obs.longname, "780M"), "decoder is not the Radeon 780M");
    CHECK(obs.va_caps, "vah264dec src caps stay VA or DMA-BUF");
    CHECK(obs.buffers >= NUM_FRAMES, "decoder delivered the clip");
    CHECK(obs.device_buffers == obs.buffers && obs.buffers > 0, "every decoded buffer is device memory");

    g_snprintf(ipc, sizeof ipc, "%s/src/apps/sample_apps/deepstream-ipc-test/deepstream_ipc_test_app.c",
               MAINSTREAM_REPO_ROOT);
    g_snprintf(ipcsr, sizeof ipcsr,
               "%s/src/apps/reference_apps/deepstream-ipc-test-sr/deepstream_ipc_test_app.c",
               MAINSTREAM_REPO_ROOT);
    force_ipc = source_forces_false(ipc);
    force_sr = source_forces_false(ipcsr);
    printf("ipc file-loop=false force %s\n", force_ipc ? "present" : "absent");
    printf("ipc-sr file-loop=false force %s\n", force_sr ? "present" : "absent");
    CHECK(!force_ipc, "deepstream-ipc-test no longer forces file-loop FALSE");
    CHECK(!force_sr, "deepstream-ipc-test-sr no longer forces file-loop FALSE");

done:
    if (msg)
        gst_message_unref(msg);
    if (pipe)
        gst_element_set_state(pipe, GST_STATE_NULL);
    if (bus)
        gst_object_unref(bus);
    if (src)
        gst_object_unref(src);
    if (pipe)
        gst_object_unref(pipe);
    g_free(desc);
    g_free(uri);
    g_free(clip);
    if (dir) {
        gchar *built = g_build_filename(dir, "clip.mp4", NULL);
        unlink(built);
        g_free(built);
        rmdir(dir);
    }
    g_free(dir);
    if (g_fail) {
        fprintf(stderr, "nvurisrcbin file-eos: failed (%d)\n", g_fail);
        return 1;
    }
    printf("nvurisrcbin file-eos: passed\n");
    return 0;
}
