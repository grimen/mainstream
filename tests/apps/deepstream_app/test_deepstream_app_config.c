/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * deepstream-app full-config conformance (issue #378), black-box via the CLI.
 *
 * Contract sources (written before the implementation, not mirrored from it):
 *   - shipped Apache sample configs: deepstream-test5/configs/
 *     test5_config_file_src_infer.{txt,yml}, sources_4.csv and
 *     tools/yolo_deepstream/.../deepstream_app_config_yolo.txt. Only paths
 *     and model files change here: generated clip, dummy nvinfer.
 *   - the documented deepstream-app behaviour in the Apache sources:
 *     deepstream_app_main.c (CLI -c/-i/-t/-v, runtime keys h/p/r/q, SIGINT,
 *     "**PERF:" header "FPS <i> (Avg)", "App run successful|failed"),
 *     deepstream_app_config_parser{,_yaml}.c(pp) (INI .txt vs .yml, [sourceN] type
 *     2/3 + num-sources, enable=0, relative file:// URIs and config-file
 *     paths resolved against the config dir, csv-file-path, [secondary-gieN]),
 *     deepstream_sink_bin.c (sink type 1/3; container 1=mp4 2=mkv, codec 1=h264
 *     2=h265), deepstream_app.c (tiler rows/columns re-layout when fewer tiles
 *     than sources; GST_DEBUG_DUMP_DOT_DIR "ds-app-playing" dump).
 *
 * SKIP without nvinfer / nvurisrcbin factories or a clip encoder.
 */
#define _GNU_SOURCE /* memmem */
#include <gst/gst.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef GST_PLUGIN_DIR
#define GST_PLUGIN_DIR "."
#endif
#ifndef DEEPSTREAM_APP_BIN
#define DEEPSTREAM_APP_BIN ""
#endif

#define FRAME_W 320
#define FRAME_H 240
#define CLIP_FRAMES 60       /* 2 s at 30 fps: perf interval 1 s fires */
#define LONG_CLIP_FRAMES 450 /* 15 s: must be cut short by q / SIGINT */

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static char g_dir[256];
static const unsigned char EBML[4] = {0x1a, 0x45, 0xdf, 0xa3}; /* Matroska magic */

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static void try_load(const char *name)
{
    char path[512];
    GError *err = NULL;
    GstPlugin *p;
    snprintf(path, sizeof path, "%s/%s.so", GST_PLUGIN_DIR, name);
    p = gst_plugin_load_file(path, &err);
    if (!p) {
        g_clear_error(&err);
        return;
    }
    gst_object_unref(p);
}

static gchar *path_in(const char *name)
{
    return g_build_filename(g_dir, name, NULL);
}

static void write_file(const char *name, const char *content)
{
    gchar *p = path_in(name);
    GError *err = NULL;
    CHECK(g_file_set_contents(p, content, -1, &err), name);
    g_clear_error(&err);
    g_free(p);
}

static gboolean generate_clip(const char *name, int frames)
{
    gchar *path = path_in(name);
    gchar *desc;
    GError *err = NULL;
    GstElement *pipe;
    GstBus *bus;
    GstMessage *msg;
    gboolean ok;

    if (!have_factory("x264enc") || !have_factory("h264parse") || !have_factory("qtmux")) {
        g_free(path);
        return FALSE;
    }
    desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                           "video/x-raw,format=I420,width=%d,height=%d,framerate=30/1 ! "
                           "x264enc tune=zerolatency speed-preset=ultrafast bframes=0 "
                           "key-int-max=15 ! h264parse ! qtmux ! filesink location=%s",
                           frames, FRAME_W, FRAME_H, path);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    if (!pipe) {
        g_clear_error(&err);
        g_free(path);
        return FALSE;
    }
    bus = gst_element_get_bus(pipe);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    msg = gst_bus_timed_pop_filtered(bus, 60 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    ok = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    ok = ok && access(path, R_OK) == 0;
    g_free(path);
    return ok;
}

typedef struct {
    int status; /* waitpid status, or -1 when the child had to be killed */
    gchar *out; /* stdout + stderr */
    double secs;
} RunResult;

/* Spawn deepstream-app with argv (NULL-terminated, argv[0] filled in here).
 * After `key_after_ms` (>=0) write `key` on stdin; after `sig_after_ms`
 * (>=0) send SIGINT. Kill after timeout_ms. */
static RunResult run_app(const char *const *args, const char *dot_dir, int key_after_ms, char key,
                         int sig_after_ms, int timeout_ms)
{
    RunResult r = {-1, NULL, 0};
    GPtrArray *argv = g_ptr_array_new();
    gchar **envp = g_get_environ();
    GString *buf = g_string_new(NULL);
    GPid pid = 0;
    gint in_fd = -1, out_fd = -1, err_fd = -1;
    GError *err = NULL;
    gint64 t0 = g_get_monotonic_time();
    gboolean key_sent = FALSE, sig_sent = FALSE, done = FALSE;

    g_ptr_array_add(argv, (gpointer)DEEPSTREAM_APP_BIN);
    for (; args && *args; args++)
        g_ptr_array_add(argv, (gpointer)*args);
    g_ptr_array_add(argv, NULL);

    if (!g_environ_getenv(envp, "GST_PLUGIN_PATH"))
        envp = g_environ_setenv(envp, "GST_PLUGIN_PATH", GST_PLUGIN_DIR, TRUE);
    if (g_strcmp0(g_getenv("MAINSTREAM_545_HARDWARE"), "1") == 0)
        envp = g_environ_setenv(envp, "GST_DEBUG", "nvinfer:2", TRUE);
    if (dot_dir)
        envp = g_environ_setenv(envp, "GST_DEBUG_DUMP_DOT_DIR", dot_dir, TRUE);
    else
        envp = g_environ_unsetenv(envp, "GST_DEBUG_DUMP_DOT_DIR");

    if (!g_spawn_async_with_pipes(g_dir, (gchar **)argv->pdata, envp, G_SPAWN_DO_NOT_REAP_CHILD,
                                  NULL, NULL, &pid, &in_fd, &out_fd, &err_fd, &err)) {
        fprintf(stderr, "spawn: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        g_ptr_array_free(argv, TRUE);
        g_strfreev(envp);
        r.out = g_string_free(buf, FALSE);
        return r;
    }
    g_ptr_array_free(argv, TRUE);
    g_strfreev(envp);

    while (!done) {
        struct pollfd pf[2] = {{out_fd, POLLIN, 0}, {err_fd, POLLIN, 0}};
        int elapsed = (int)((g_get_monotonic_time() - t0) / 1000);
        int st = 0;
        char tmp[4096];

        if (poll(pf, 2, 50) > 0) {
            for (int i = 0; i < 2; i++) {
                if (pf[i].revents & (POLLIN | POLLHUP)) {
                    ssize_t n = read(pf[i].fd, tmp, sizeof tmp);
                    if (n > 0)
                        g_string_append_len(buf, tmp, n);
                }
            }
        }
        if (key_after_ms >= 0 && !key_sent && elapsed >= key_after_ms) {
            char k[2] = {key, '\n'};
            if (write(in_fd, k, 2) != 2)
                fprintf(stderr, "stdin write failed: %s\n", strerror(errno));
            key_sent = TRUE;
        }
        if (sig_after_ms >= 0 && !sig_sent && elapsed >= sig_after_ms) {
            kill(pid, SIGINT);
            sig_sent = TRUE;
        }
        if (waitpid(pid, &st, WNOHANG) == pid) {
            ssize_t n;
            r.status = st;
            while ((n = read(out_fd, tmp, sizeof tmp)) > 0)
                g_string_append_len(buf, tmp, n);
            while ((n = read(err_fd, tmp, sizeof tmp)) > 0)
                g_string_append_len(buf, tmp, n);
            done = TRUE;
        }
        else if (elapsed > timeout_ms) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            fprintf(stderr, "deepstream-app killed after %d ms\n", timeout_ms);
            r.status = -1;
            done = TRUE;
        }
    }
    r.secs = (g_get_monotonic_time() - t0) / 1e6;
    close(in_fd);
    close(out_fd);
    close(err_fd);
    g_spawn_close_pid(pid);
    r.out = g_string_free(buf, FALSE);
    fputs(r.out, stdout);
    printf("-- exit status %d after %.2f s\n", r.status, r.secs);
    return r;
}

static gboolean exited_ok(const RunResult *r)
{
    return r->status != -1 && WIFEXITED(r->status) && WEXITSTATUS(r->status) == 0;
}

static gboolean exited_err(const RunResult *r)
{
    return r->status != -1 && WIFEXITED(r->status) && WEXITSTATUS(r->status) != 0;
}

static gboolean file_has_magic(const char *name, long off, const void *magic, size_t n)
{
    gchar *p = path_in(name);
    gchar *data = NULL;
    gsize len = 0;
    gboolean ok = g_file_get_contents(p, &data, &len, NULL) && len >= (gsize)off + n &&
                  memcmp(data + off, magic, n) == 0;
    g_free(data);
    g_free(p);
    return ok;
}

static gboolean file_contains(const char *name, const char *needle)
{
    gchar *p = path_in(name);
    gchar *data = NULL;
    gsize len = 0;
    gboolean ok = FALSE;
    if (g_file_get_contents(p, &data, &len, NULL))
        ok = memmem(data, len, needle, strlen(needle)) != NULL; /* binary-safe */
    g_free(data);
    g_free(p);
    return ok;
}

static gboolean exists(const char *name)
{
    gchar *p = path_in(name);
    gboolean ok = access(p, F_OK) == 0;
    g_free(p);
    return ok;
}

/* Contents of the newest *ds-app-playing.dot in dir, or NULL. */
static gchar *read_playing_dot(const char *dir)
{
    GDir *d = g_dir_open(dir, 0, NULL);
    const gchar *n;
    gchar *content = NULL;
    if (!d)
        return NULL;
    while ((n = g_dir_read_name(d))) {
        if (g_str_has_suffix(n, "ds-app-playing.dot")) {
            gchar *p = g_build_filename(dir, n, NULL);
            g_free(content);
            content = NULL;
            g_file_get_contents(p, &content, NULL, NULL);
            g_free(p);
        }
    }
    g_dir_close(d);
    return content;
}

static guint count_substr(const char *hay, const char *needle)
{
    guint n = 0;
    const char *p = hay;
    while (p && (p = strstr(p, needle))) {
        n++;
        p += strlen(needle);
    }
    return n;
}

static guint count_va_decoder_device(const char *dot, const char *device)
{
    guint count = 0;
    const char *p = dot;
    while ((p = strstr(p, "label=\"GstVaH264Dec\\n"))) {
        const char *end = strstr(p, "\";");
        const char *path = strstr(p, device);
        if (path && (!end || path < end))
            count++;
        p += strlen("label=\"GstVaH264Dec\\n");
    }
    return count;
}

static guint count_decoder_vamemory_edges(const char *dot)
{
    guint count = 0;
    gchar **lines = g_strsplit(dot, "\n", -1);
    for (guint i = 0; lines[i]; i++) {
        if (strstr(lines[i], "node_dec_") && strstr(lines[i], "_node_src_") &&
            strstr(lines[i], "-> node_outcaps_") &&
            strstr(lines[i], "[label=\"video/x-raw(memory:VAMemory)\\l"))
            count++;
    }
    g_strfreev(lines);
    return count;
}

/* #545: prove the selected decoder, negotiated memory, and downstream device
 * consumption for each successful app graph. The DOT graph is generated by
 * GStreamer from the live elements, rather than inferred from the config. */
static void check_hardware_run(const RunResult *r, const char *dot_dir, guint sources)
{
    if (g_strcmp0(g_getenv("MAINSTREAM_545_HARDWARE"), "1") != 0)
        return;
    gchar *dot = read_playing_dot(dot_dir);
    CHECK(dot != NULL, "hardware: live playing graph exists");
    if (dot) {
        CHECK(count_substr(dot, "GstVaH264Dec\\n") == sources,
              "hardware: every source selected VA H.264");
        CHECK(count_va_decoder_device(dot, "device-path=\\\"/dev/dri/renderD128\\\"") == sources,
              "hardware: every VA decoder selected renderD128");
        CHECK(count_substr(dot, "va-memory=TRUE") == sources,
              "hardware: every decoder requested VAMemory");
        CHECK(count_decoder_vamemory_edges(dot) == sources,
              "hardware: each VA decoder negotiated VAMemory on its output edge");
        CHECK(strstr(dot, "avdec_h264") == NULL && strstr(dot, "openh264dec") == NULL,
              "hardware: no software H.264 decoder");
    }
    CHECK(strstr(r->out, "nvinfer read CUDA_DEVICE NvBufSurface") != NULL,
          "hardware: nvinfer consumed a HIP GPU 0 device surface");
    unsigned gpu0_mux = 0, host_mux = 0, gpu0_infer = 0, host_infer = 0;
    const char *stats = strstr(r->out, "gpu0-mux=");
    if (stats)
        (void)sscanf(stats, "gpu0-mux=%u host-mux=%u gpu0-infer-in=%u host-infer-in=%u", &gpu0_mux,
                     &host_mux, &gpu0_infer, &host_infer);
    CHECK(gpu0_mux > 0 && gpu0_infer > 0 && host_mux == 0 && host_infer == 0,
          "hardware: mux and nvinfer sink observed only GPU 0 device surfaces");
    unsigned hip_compose = 0;
    const char *hip_stats = strstr(r->out, "gpu0-hip-compose=");
    if (hip_stats)
        (void)sscanf(hip_stats, "gpu0-hip-compose=%u", &hip_compose);
    CHECK(hip_compose > 0, "hardware: mux completed HIP work on GPU 0");
    unsigned va_direct = 0, va_host_bridge = 0;
    const char *va_stats = strstr(r->out, "va-direct-import=");
    if (va_stats)
        (void)sscanf(va_stats, "va-direct-import=%u va-host-bridge=%u", &va_direct,
                     &va_host_bridge);
    CHECK(va_direct >= sources && va_host_bridge == 0,
          "hardware: each VA stream reached HIP without a mandatory host bridge");
    printf("hardware app: VA=%u VAMemory=%u renderD128=%u infer-device=%u\n",
           dot ? count_substr(dot, "GstVaH264Dec\\n") : 0,
           dot ? count_substr(dot, "video/x-raw(memory:VAMemory)\\l") : 0,
           dot ? count_va_decoder_device(dot, "device-path=\\\"/dev/dri/renderD128\\\"") : 0,
           count_substr(r->out, "nvinfer read CUDA_DEVICE NvBufSurface"));
    g_free(dot);
}

static void write_infer_configs(void)
{
    write_file("pgie.txt", "[property]\n"
                           "gpu-id=0\n"
                           "batch-size=3\n"
                           "network-mode=0\n"
                           "network-type=0\n"
                           "gie-unique-id=1\n"
                           "process-mode=1\n");
    write_file("sgie.txt", "[property]\n"
                           "gpu-id=0\n"
                           "batch-size=16\n"
                           "network-type=1\n"
                           "gie-unique-id=4\n"
                           "operate-on-gie-id=1\n"
                           "process-mode=2\n");
}

/* test5_config_file_src_infer.txt shape, adapted paths (relative on purpose). */
static const char *INI_TEST5 = "[application]\n"
                               "enable-perf-measurement=1\n"
                               "perf-measurement-interval-sec=1\n"
                               "[tiled-display]\n"
                               "enable=1\n"
                               "rows=1\n"
                               "columns=1\n"
                               "width=320\n"
                               "height=240\n"
                               "gpu-id=0\n"
                               "nvbuf-memory-type=0\n"
                               "[source0]\n"
                               "enable=1\n"
                               "type=3\n"
                               "uri=file://clip.mp4\n"
                               "num-sources=2\n"
                               "gpu-id=0\n"
                               "nvbuf-memory-type=0\n"
                               "[source1]\n"
                               "enable=1\n"
                               "type=2\n"
                               "uri=file://clip.mp4\n"
                               "gpu-id=0\n"
                               "[source2]\n"
                               "enable=0\n"
                               "type=2\n"
                               "uri=file:///nonexistent/disabled.mp4\n"
                               "[sink0]\n"
                               "enable=1\n"
                               "type=1\n"
                               "sync=1\n"
                               "source-id=0\n"
                               "gpu-id=0\n"
                               "[sink1]\n"
                               "enable=1\n"
                               "type=3\n"
                               "container=2\n"
                               "codec=1\n"
                               "sync=0\n"
                               "bitrate=500000\n"
                               "output-file=out_ini.mkv\n"
                               "source-id=0\n"
                               "[sink2]\n"
                               "enable=0\n"
                               "type=3\n"
                               "container=1\n"
                               "codec=1\n"
                               "output-file=never.mp4\n"
                               "[osd]\n"
                               "enable=1\n"
                               "gpu-id=0\n"
                               "border-width=1\n"
                               "text-size=15\n"
                               "text-color=1;1;1;1;\n"
                               "text-bg-color=0.3;0.3;0.3;1\n"
                               "font=Arial\n"
                               "show-clock=0\n"
                               "clock-x-offset=800\n"
                               "clock-y-offset=820\n"
                               "clock-text-size=12\n"
                               "clock-color=1;0;0;0\n"
                               "nvbuf-memory-type=0\n"
                               "[streammux]\n"
                               "gpu-id=0\n"
                               "live-source=0\n"
                               "batch-size=3\n"
                               "batched-push-timeout=40000\n"
                               "width=320\n"
                               "height=240\n"
                               "enable-padding=0\n"
                               "nvbuf-memory-type=0\n"
                               "[primary-gie]\n"
                               "enable=1\n"
                               "gpu-id=0\n"
                               "batch-size=3\n"
                               "bbox-border-color0=1;0;0;1\n"
                               "interval=0\n"
                               "gie-unique-id=1\n"
                               "config-file=pgie.txt\n"
                               "[secondary-gie0]\n"
                               "enable=1\n"
                               "gpu-id=0\n"
                               "gie-unique-id=4\n"
                               "operate-on-gie-id=1\n"
                               "operate-on-class-ids=0;\n"
                               "batch-size=16\n"
                               "config-file=sgie.txt\n"
                               "[secondary-gie1]\n"
                               "enable=0\n"
                               "gie-unique-id=5\n"
                               "operate-on-gie-id=1\n"
                               "config-file=sgie.txt\n"
                               "[tracker]\n"
                               "enable=1\n"
                               "tracker-width=320\n"
                               "tracker-height=256\n"
                               "gpu-id=0\n"
                               "display-tracking-id=1\n"
                               "[tests]\n"
                               "file-loop=0\n";

static void test_ini_test5(void)
{
    const char *args[] = {"-c", "test5.txt", NULL};
    gchar *dot_dir = path_in("dot-ini");
    RunResult r;
    gchar *dot;

    printf("== INI test5-shaped config (.txt)\n");
    g_mkdir_with_parents(dot_dir, 0755);
    write_file("test5.txt", INI_TEST5);
    r = run_app(args, dot_dir, -1, 0, -1, 90000);
    check_hardware_run(&r, dot_dir, 3);

    CHECK(exited_ok(&r), "INI: deepstream-app -c test5.txt exits 0");
    CHECK(strstr(r.out, "App run successful") != NULL, "INI: 'App run successful'");
    CHECK(strstr(r.out, "**PERF:") != NULL, "INI: [application] perf → **PERF: lines");
    /* source0 type=3 num-sources=2 + source1 type=2; source2 enable=0 */
    CHECK(strstr(r.out, "FPS 2 (Avg)") != NULL, "INI: 3 sources in PERF header");
    CHECK(strstr(r.out, "FPS 3 (Avg)") == NULL, "INI: disabled [source2] not built");
    CHECK(!strstr(r.out, "videotestsrc"), "INI: no generated-source fallback");

    /* container=1 (mp4) is covered by the single-source case: a multi-source
     * batch into qtmux needs monotonic nvstreammux output PTS (follow-up). */
    CHECK(file_has_magic("out_ini.mkv", 0, EBML, 4), "INI: [sink1] type=3 container=2 → MKV");
    CHECK(file_contains("out_ini.mkv", "V_MPEG4/ISO/AVC"), "INI: codec=1 → H.264");
    CHECK(!exists("never.mp4"), "INI: [sink2] enable=0 not built");

    dot = read_playing_dot(dot_dir);
    CHECK(dot != NULL, "INI: GST_DEBUG_DUMP_DOT_DIR → *ds-app-playing.dot");
    if (dot) {
        CHECK(count_substr(dot, "GstNvInfer\\n") == 2,
              "INI: primary + one enabled secondary nvinfer");
        CHECK(strstr(dot, "unique-id=4") != NULL, "INI: [secondary-gie0] gie-unique-id=4");
        CHECK(strstr(dot, "infer-on-gie-id=1") != NULL,
              "INI: [secondary-gie0] operate-on-gie-id=1");
        CHECK(strstr(dot, "process-mode=secondary") != NULL ||
                  strstr(dot, "process-mode=2") != NULL,
              "INI: secondary gie process-mode 2");
        CHECK(strstr(dot, "GstNvTracker\\n") != NULL, "INI: [tracker] enable=1");
        CHECK(strstr(dot, "tracker-width=320") != NULL, "INI: tracker-width applied");
        CHECK(strstr(dot, "GstNvMultiStreamTiler\\n") != NULL, "INI: [tiled-display]");
        CHECK(strstr(dot, "rows=3") != NULL, "INI: tiler re-layout 1x1 → 3 rows for 3 sources");
        CHECK(strstr(dot, "GstNvDsOsd\\n") != NULL, "INI: [osd] enable=1");
        CHECK(strstr(dot, "GstFakeSink\\n") != NULL, "INI: [sink0] type=1 fakesink");
        CHECK(count_substr(dot, "GstNvUriSrcBin\\n") == 3, "INI: 3 nvurisrcbin sources");
        CHECK(strstr(dot, "batch-size=3") != NULL, "INI: streammux batch-size=3");
    }
    g_free(dot);
    g_free(r.out);
    g_free(dot_dir);
}

/* test5_config_file_src_infer.yml shape with source csv-file-path. */
static const char *YML_TEST5 = "application:\n"
                               "  enable-perf-measurement: 1\n"
                               "  perf-measurement-interval-sec: 1\n"
                               "tiled-display:\n"
                               "  enable: 1\n"
                               "  rows: 2\n"
                               "  columns: 2\n"
                               "  width: 320\n"
                               "  height: 240\n"
                               "  gpu-id: 0\n"
                               "  nvbuf-memory-type: 0\n"
                               "source:\n"
                               "  csv-file-path: sources.csv\n"
                               "sink0:\n"
                               "  enable: 1\n"
                               "  type: 1\n"
                               "  sync: 1\n"
                               "  source-id: 0\n"
                               "  gpu-id: 0\n"
                               "  nvbuf-memory-type: 0\n"
                               "sink1:\n"
                               "  enable: 1\n"
                               "  type: 3\n"
                               "  container: 2\n"
                               "  codec: 2\n"
                               "  sync: 0\n"
                               "  bitrate: 500000\n"
                               "  output-file: out.mkv\n"
                               "  source-id: 0\n"
                               "sink2:\n"
                               "  enable: 0\n"
                               "  type: 3\n"
                               "  container: 1\n"
                               "  codec: 1\n"
                               "  output-file: never.mp4\n"
                               "osd:\n"
                               "  enable: 1\n"
                               "  gpu-id: 0\n"
                               "  border-width: 1\n"
                               "  text-size: 15\n"
                               "  text-color: 1;1;1;1\n"
                               "  text-bg-color: 0.3;0.3;0.3;1\n"
                               "  font: Arial\n"
                               "  show-clock: 0\n"
                               "  clock-x-offset: 800\n"
                               "  clock-y-offset: 820\n"
                               "  clock-text-size: 12\n"
                               "  clock-color: 1;0;0;0\n"
                               "  nvbuf-memory-type: 0\n"
                               "streammux:\n"
                               "  gpu-id: 0\n"
                               "  live-source: 0\n"
                               "  batch-size: 3\n"
                               "  batched-push-timeout: 40000\n"
                               "  width: 320\n"
                               "  height: 240\n"
                               "  enable-padding: 0\n"
                               "  nvbuf-memory-type: 0\n"
                               "primary-gie:\n"
                               "  enable: 1\n"
                               "  gpu-id: 0\n"
                               "  batch-size: 3\n"
                               "  bbox-border-color0: 1;0;0;1\n"
                               "  nvbuf-memory-type: 0\n"
                               "  interval: 0\n"
                               "  gie-unique-id: 1\n"
                               "  config-file: pgie.txt\n"
                               "tracker:\n"
                               "  enable: 1\n"
                               "  tracker-width: 320\n"
                               "  tracker-height: 256\n"
                               "  gpu-id: 0\n"
                               "  display-tracking-id: 1\n"
                               "tests:\n"
                               "  file-loop: 0\n";

static void test_yml_test5_csv(void)
{
    const char *args[] = {"-c", "test5.yml", NULL};
    gchar *dot_dir = path_in("dot-yml");
    RunResult r;
    gchar *dot;

    printf("== YAML test5-shaped config with csv-file-path\n");
    g_mkdir_with_parents(dot_dir, 0755);
    /* sources_4.csv header; row 2 disabled; type=3 num-sources=2 expands */
    write_file("sources.csv", "enable,type,uri,num-sources,gpu-id,nvbuf-memory-type\n"
                              "1,3,file://clip.mp4,2,0,0\n"
                              "0,2,file:///nonexistent/disabled.mp4,1,0,0\n"
                              "1,2,file://clip.mp4,1,0,0\n");
    write_file("test5.yml", YML_TEST5);
    r = run_app(args, dot_dir, -1, 0, -1, 90000);
    check_hardware_run(&r, dot_dir, 3);

    CHECK(exited_ok(&r), "YAML: deepstream-app -c test5.yml exits 0");
    CHECK(strstr(r.out, "**PERF:") != NULL, "YAML: perf → **PERF: lines");
    CHECK(strstr(r.out, "FPS 2 (Avg)") != NULL, "YAML: csv → 3 sources in PERF header");
    CHECK(strstr(r.out, "FPS 3 (Avg)") == NULL, "YAML: disabled csv row not built");
    CHECK(file_has_magic("out.mkv", 0, EBML, 4), "YAML: container=2 → Matroska (EBML)");
    CHECK(file_contains("out.mkv", "V_MPEGH/ISO/HEVC"), "YAML: codec=2 → H.265");
    CHECK(!exists("never.mp4"), "YAML: sink2 enable=0 not built");

    dot = read_playing_dot(dot_dir);
    CHECK(dot != NULL, "YAML: *ds-app-playing.dot");
    if (dot) {
        CHECK(count_substr(dot, "GstNvUriSrcBin\\n") == 3, "YAML: 3 nvurisrcbin sources");
        CHECK(strstr(dot, "GstNvTracker\\n") != NULL, "YAML: tracker group parsed");
        CHECK(strstr(dot, "GstNvDsOsd\\n") != NULL, "YAML: osd group parsed");
        CHECK(count_substr(dot, "GstNvInfer\\n") == 1, "YAML: primary gie only");
    }
    g_free(dot);
    g_free(r.out);
    g_free(dot_dir);
}

static const char *INI_SINGLE = "[source0]\n"
                                "enable=1\n"
                                "type=2\n"
                                "uri=%s\n"
                                "[streammux]\n"
                                "batch-size=1\n"
                                "width=320\n"
                                "height=240\n"
                                "[primary-gie]\n"
                                "enable=1\n"
                                "gie-unique-id=1\n"
                                "config-file=pgie.txt\n"
                                "[sink0]\n"
                                "enable=1\n"
                                "type=1\n"
                                "sync=%d\n"
                                "[tests]\n"
                                "file-loop=%d\n";

static void test_mp4_sinks(void)
{
    const char *args[] = {"-c", "mp4.txt", NULL};
    gchar *dot_dir = path_in("dot-mp4");
    gchar *ini = g_strdup_printf(INI_SINGLE, "file://clip.mp4", 0, 0);
    gchar *cfg = g_strconcat(ini,
                             "[sink1]\nenable=1\ntype=3\ncontainer=1\ncodec=1\nsync=0\n"
                             "bitrate=500000\noutput-file=out.mp4\n"
                             "[sink2]\nenable=1\ntype=3\ncontainer=1\ncodec=3\nsync=0\n"
                             "bitrate=500000\noutput-file=out_mpeg4.mp4\n",
                             NULL);
    RunResult r;

    printf("== sink type=3 container=1 (mp4), codec=1 (h264) and codec=3 (mpeg4)\n");
    g_mkdir_with_parents(dot_dir, 0755);
    write_file("mp4.txt", cfg);
    r = run_app(args, dot_dir, -1, 0, -1, 60000);
    check_hardware_run(&r, dot_dir, 1);
    CHECK(exited_ok(&r), "mp4: exits 0");
    CHECK(file_has_magic("out.mp4", 4, "ftyp", 4), "mp4: container=1 → MP4 (ftyp)");
    CHECK(file_contains("out.mp4", "moov"), "mp4: finalized at EOS (moov)");
    CHECK(file_contains("out.mp4", "avc1"), "mp4: codec=1 → H.264 (avc1)");
    CHECK(file_has_magic("out_mpeg4.mp4", 4, "ftyp", 4), "mp4: second file sink");
    CHECK(file_contains("out_mpeg4.mp4", "mp4v"), "mp4: codec=3 → MPEG-4 part 2 (mp4v)");
    g_free(r.out);
    g_free(cfg);
    g_free(ini);
    g_free(dot_dir);
}

static void test_cli_flags(void)
{
    gchar *dot_dir = path_in("dot-cli");
    gchar *clip_uri = g_strdup_printf("file://%s/clip.mp4", g_dir);
    const char *args_i[] = {"-c", "single.txt", "-i", clip_uri, "-t", NULL};
    const char *args_v[] = {"--version", NULL};
    const char *args_none[] = {NULL};
    gchar *ini = g_strdup_printf(INI_SINGLE, "@@", 0, 0);
    gchar **parts = g_strsplit(ini, "uri=@@\n", -1);
    RunResult r;

    /* deepstream_app_main.c: -i fills source0's uri before the config is
     * parsed, so it provides the uri of a [source0] that has none. */
    printf("== CLI -i / -t / --version\n");
    g_mkdir_with_parents(dot_dir, 0755);
    g_free(ini);
    ini = g_strjoinv("", parts);
    g_strfreev(parts);
    write_file("single.txt", ini);
    r = run_app(args_i, dot_dir, -1, 0, -1, 60000);
    check_hardware_run(&r, dot_dir, 1);
    CHECK(exited_ok(&r), "CLI: -i provides [source0] uri, -t accepted → exit 0");
    g_free(r.out);

    r = run_app(args_v, NULL, -1, 0, -1, 20000);
    CHECK(exited_ok(&r), "CLI: --version exits 0");
    CHECK(strstr(r.out, "deepstream-app version") != NULL, "CLI: --version prints version");
    g_free(r.out);

    r = run_app(args_none, NULL, -1, 0, -1, 20000);
    CHECK(exited_err(&r), "CLI: no -c → non-zero exit");
    g_free(r.out);

    g_free(ini);
    g_free(clip_uri);
    g_free(dot_dir);
}

static void test_runtime_controls(void)
{
    const char *args[] = {"-c", "long.txt", NULL};
    gchar *dot_quit = path_in("dot-quit");
    gchar *dot_sigint = path_in("dot-sigint");
    /* uri relative to the config dir; sinks sync=1 → real time */
    gchar *ini = g_strdup_printf(INI_SINGLE, "file://long.mp4", 1, 1);
    RunResult r;

    printf("== runtime 'q' and SIGINT on a 15 s real-time clip with file-loop=1\n");
    g_mkdir_with_parents(dot_quit, 0755);
    g_mkdir_with_parents(dot_sigint, 0755);
    write_file("long.txt", ini);

    r = run_app(args, dot_quit, 1500, 'q', -1, 30000);
    check_hardware_run(&r, dot_quit, 1);
    CHECK(exited_ok(&r), "runtime: 'q' on stdin quits with exit 0");
    CHECK(r.secs < 10.0, "runtime: 'q' stops before the clip ends");
    CHECK(strstr(r.out, "Quitting") != NULL, "runtime: 'Quitting'");
    g_free(r.out);

    r = run_app(args, dot_sigint, -1, 0, 1500, 30000);
    check_hardware_run(&r, dot_sigint, 1);
    CHECK(exited_ok(&r), "runtime: SIGINT quits with exit 0");
    CHECK(r.secs < 10.0, "runtime: SIGINT stops before the clip ends");
    g_free(r.out);

    g_free(ini);
    g_free(dot_quit);
    g_free(dot_sigint);
}

static void test_errors(void)
{
    const char *args_sink[] = {"-c", "bad_sink.txt", NULL};
    const char *args_missing[] = {"-c", "does-not-exist.txt", NULL};
    gchar *ini = g_strdup_printf(INI_SINGLE, "file://clip.mp4", 0, 0);
    gchar *bad;
    RunResult r;

    printf("== config errors fail loudly (no silent fallback)\n");
    /* [sink1] type=5 (nvdrmvideosink, Jetson/DRM only) cannot be built here */
    bad = g_strconcat(ini, "[sink1]\nenable=1\ntype=5\n", NULL);
    write_file("bad_sink.txt", bad);
    r = run_app(args_sink, NULL, -1, 0, -1, 30000);
    CHECK(exited_err(&r), "errors: unbuildable sink type → non-zero exit");
    CHECK(strstr(r.out, "App run failed") != NULL, "errors: 'App run failed'");
    g_free(r.out);

    r = run_app(args_missing, NULL, -1, 0, -1, 30000);
    CHECK(exited_err(&r), "errors: missing config file → non-zero exit");
    g_free(r.out);

    g_free(bad);
    g_free(ini);
}

int main(int argc, char **argv)
{
    char tmpl[] = "/tmp/deepstream-app-cfg-XXXXXX";
    char *dir;

    gst_init(&argc, &argv);
    try_load("gstnvinfer");
    try_load("gstnvurisrcbin");

    const char *const required_elements[] = {
        "avenc_mpeg4",     "x264enc", "x265enc",     "h264parse",    "h265parse",
        "mpeg4videoparse", "qtmux",   "matroskamux", "videotestsrc", "filesink",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(required_elements); i++) {
        if (!have_factory(required_elements[i])) {
            fprintf(stderr,
                    "missing hard dependency: %s (gst-libav provides avenc_mpeg4); "
                    "run tests in the configured GStreamer environment\n",
                    required_elements[i]);
            return 1;
        }
    }

    if (!DEEPSTREAM_APP_BIN[0] || access(DEEPSTREAM_APP_BIN, X_OK) != 0) {
        if (g_strcmp0(g_getenv("MAINSTREAM_545_HARDWARE"), "1") == 0)
            return 1;
        printf("SKIP no deepstream-app binary\n");
        return 0;
    }
    if (!have_factory("nvinfer") || !have_factory("nvurisrcbin")) {
        if (g_strcmp0(g_getenv("MAINSTREAM_545_HARDWARE"), "1") == 0)
            return 1;
        printf("SKIP without nvinfer / nvurisrcbin factories\n");
        return 0;
    }
    dir = mkdtemp(tmpl);
    if (!dir) {
        fprintf(stderr, "mkdtemp failed\n");
        return 1;
    }
    g_strlcpy(g_dir, dir, sizeof g_dir);
    if (!generate_clip("clip.mp4", CLIP_FRAMES) || !generate_clip("long.mp4", LONG_CLIP_FRAMES)) {
        if (g_strcmp0(g_getenv("MAINSTREAM_545_HARDWARE"), "1") == 0)
            return 1;
        printf("SKIP no x264enc/h264parse/qtmux to generate the input clip\n");
        return 0;
    }
    write_infer_configs();

    test_ini_test5();
    test_yml_test5_csv();
    test_mp4_sinks();
    test_cli_flags();
    test_runtime_controls();
    test_errors();

    if (g_fail) {
        fprintf(stderr, "%d FAIL (artifacts in %s)\n", g_fail, g_dir);
        return 1;
    }
    printf("deepstream_app_config: ok\n");
    return 0;
}
