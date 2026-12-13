/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsosd draws into the NVMM frame it is given (DS: gst-nvdsosd draws in
 * place on the NvBufSurface with nvll_osd, CPU or GPU process-mode alike, and
 * pushes the same buffer downstream). So a box drawn on an NVMM frame must be
 * there for every consumer after it: a device consumer (nvvideoconvert
 * NVMM -> NVMM) as well as a host download, whether nvdsosd sits right after
 * nvstreammux or after nvmultistreamtiler.
 *
 * Runs on the RX 7900 XT with HIP surfaces. Each case runs in a child
 * process so a crash fails that case only. This test does not SKIP.
 */
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <gst/gst.h>

#include "gstnvdsmeta.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define W 640
#define H 360
#define FRAMES 6
/* The box: left 40, top 40, 200 x 150, border 4 px, opaque red. */
#define BOX_L 40
#define BOX_T 40
#define BOX_W 200
#define BOX_H 150

typedef struct {
    int frames;
    int border_red;
    int inside_dark;
} Seen;

static GstPadProbeReturn add_box(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)data;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(GST_PAD_PROBE_INFO_BUFFER(info));
    if (!batch || !batch->frame_meta_list)
        return GST_PAD_PROBE_OK;
    NvDsFrameMeta *frame = batch->frame_meta_list->data;
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->rect_params.left = BOX_L;
    obj->rect_params.top = BOX_T;
    obj->rect_params.width = BOX_W;
    obj->rect_params.height = BOX_H;
    obj->rect_params.border_width = 4;
    obj->rect_params.border_color = (NvOSD_ColorParams){1.0, 0.0, 0.0, 1.0};
    obj->unique_component_id = 1;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn look(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    Seen *seen = data;
    GstMapInfo m;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!gst_buffer_map(buf, &m, GST_MAP_READ))
        return GST_PAD_PROBE_OK;
    if (m.size >= (gsize)W * H * 4) {
        const guint8 *edge = m.data + ((gsize)(BOX_T + BOX_H / 2) * W + BOX_L + 1) * 4;
        const guint8 *mid = m.data + ((gsize)(BOX_T + BOX_H / 2) * W + BOX_L + BOX_W / 2) * 4;
        seen->border_red += edge[0] > 200 && edge[1] < 60 && edge[2] < 60;
        seen->inside_dark += mid[0] < 40 && mid[1] < 40 && mid[2] < 40;
    }
    seen->frames++;
    gst_buffer_unmap(buf, &m);
    return GST_PAD_PROBE_OK;
}

/* Exit status: 0 box everywhere, 1 box missing, 2 pipeline error. */
static int run_case(const char *before_osd, int process_mode, const char *after_osd)
{
    gchar *desc = g_strdup_printf(
        "videotestsrc num-buffers=%d pattern=black ! "
        "video/x-raw,format=NV12,width=%d,height=%d,framerate=30/1 ! nvvideoconvert ! "
        "video/x-raw(memory:NVMM),format=RGBA ! m.sink_0 nvstreammux name=m batch-size=1 "
        "width=%d height=%d ! %s nvdsosd name=osd process-mode=%d display-text=0 ! %s ! "
        "video/x-raw,format=RGBA ! fakesink name=sink sync=false",
        FRAMES, W, H, W, H, before_osd, process_mode, after_osd);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        return 2;
    }
    Seen seen = {0};
    GstElement *osd = gst_bin_get_by_name(GST_BIN(pipe), "osd");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    GstPad *osd_sink = gst_element_get_static_pad(osd, "sink");
    GstPad *sink_pad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(osd_sink, GST_PAD_PROBE_TYPE_BUFFER, add_box, NULL, NULL);
    gst_pad_add_probe(sink_pad, GST_PAD_PROBE_TYPE_BUFFER, look, &seen, NULL);
    gst_object_unref(osd_sink);
    gst_object_unref(sink_pad);
    gst_object_unref(osd);
    gst_object_unref(sink);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 30 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    int eos = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
    printf("  frames=%d border_red=%d inside_dark=%d eos=%d\n", seen.frames, seen.border_red,
           seen.inside_dark, eos);
    if (!eos)
        return 2;
    return seen.frames == FRAMES && seen.border_red == FRAMES && seen.inside_dark == FRAMES ? 0 : 1;
}

static void check_case(const char *name, const char *before_osd, int process_mode,
                       const char *after_osd)
{
    char msg[256];
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0)
        _exit(run_case(before_osd, process_mode, after_osd));
    int status = 0;
    waitpid(pid, &status, 0);
    const char *what = !WIFEXITED(status)         ? "crashed"
                       : WEXITSTATUS(status) == 2 ? "did not reach EOS"
                       : WEXITSTATUS(status) == 1 ? "lost the box"
                                                  : "ok";
    printf("%s process-mode=%d: %s\n", name, process_mode, what);
    snprintf(msg, sizeof msg, "%s process-mode=%d: box on every frame downstream (%s)", name,
             process_mode, what);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0, msg);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    const char *device_consumer =
        "nvvideoconvert ! video/x-raw(memory:NVMM),format=RGBA ! nvvideoconvert";
    for (int pm = 0; pm <= 1; pm++) {
        check_case("mux -> osd -> device convert", "", pm, device_consumer);
        check_case("mux -> osd -> host download", "", pm, "nvvideoconvert");
        check_case("tiler -> osd -> device convert", "nvmultistreamtiler width=640 height=360 !",
                   pm, device_consumer);
        check_case("tiler -> osd -> host download", "nvmultistreamtiler width=640 height=360 !", pm,
                   "nvvideoconvert");
    }
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsosd_nvmm_draw: all checks passed\n");
    return 0;
}
