/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * #754, from the issue Done line, before the element change:
 *   NVIDIA order is nvvideoconvert, then tee. The infer branch stays
 *   memory:NVMM on the RX 7900 XT. The display branch is the one that
 *   converts to system memory for the sink.
 *   deepstream-appsrc-cuda-test must use that order (streammux -> pgie ->
 *   nvvidconv2 -> tee), not the re-link that puts the tee on nvinfer.
 * A missing 7900 XT or a skipped GPU path is a failure. This test does not SKIP.
 */
#include <stdio.h>
#include <string.h>

#include <gst/allocators/gstdmabuf.h>
#include <gst/gst.h>
#include <hip/hip_runtime_api.h>

#include "nvbufsurface.h"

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
    int infer_buffers;
    int infer_nvmm;
    int infer_device;
    int display_buffers;
    int display_sysmem;
    char infer_caps[640];
    char display_caps[640];
} Obs;

static int have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return 0;
    gst_object_unref(f);
    return 1;
}

static int render_is_7900(void)
{
    FILE *f = fopen("/sys/class/drm/renderD128/device/device", "r");
    char id[32];

    if (!f)
        return 0;
    if (!fgets(id, sizeof id, f))
        id[0] = '\0';
    fclose(f);
    g_strstrip(id);
    return g_ascii_strcasecmp(id, "0x744c") == 0;
}

static void note_caps(char *dst, size_t dst_len, GstPad *pad)
{
    GstCaps *caps;
    gchar *text;

    if (dst[0] != '\0')
        return;
    caps = gst_pad_get_current_caps(pad);
    if (!caps || gst_caps_is_empty(caps)) {
        if (caps)
            gst_caps_unref(caps);
        return;
    }
    text = gst_caps_to_string(caps);
    g_strlcpy(dst, text ? text : "", dst_len);
    g_free(text);
    gst_caps_unref(caps);
}

static int caps_have_nvmm(const char *caps)
{
    return caps && strstr(caps, "memory:NVMM") != NULL;
}

static GstPadProbeReturn infer_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Obs *obs = user;
    GstBuffer *buf;
    NvBufSurface *surface;

    if (!(info->type & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    obs->infer_buffers++;
    note_caps(obs->infer_caps, sizeof obs->infer_caps, pad);
    if (caps_have_nvmm(obs->infer_caps))
        obs->infer_nvmm++;
    surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                        g_quark_from_static_string("nvbufsurface"));
    if (surface && surface->memType == NVBUF_MEM_CUDA_DEVICE && surface->gpuId == 0 &&
        surface->numFilled > 0 && surface->surfaceList && surface->surfaceList[0].dataPtr)
        obs->infer_device++;
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn display_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Obs *obs = user;
    GstBuffer *buf;
    GstMemory *mem;

    if (!(info->type & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    obs->display_buffers++;
    note_caps(obs->display_caps, sizeof obs->display_caps, pad);
    if (!caps_have_nvmm(obs->display_caps) && obs->display_caps[0] != '\0' && buf &&
        gst_buffer_n_memory(buf) > 0) {
        mem = gst_buffer_peek_memory(buf, 0);
        if (mem && mem->allocator &&
            g_str_has_prefix(G_OBJECT_TYPE_NAME(mem->allocator), "GstAllocatorSysmem"))
            obs->display_sysmem++;
    }
    return GST_PAD_PROBE_OK;
}

static int source_has(const char *path, const char *needle)
{
    gchar *text = NULL;
    int hit;

    if (!g_file_get_contents(path, &text, NULL, NULL)) {
        fprintf(stderr, "FAIL cannot read %s\n", path);
        g_fail++;
        return 0;
    }
    hit = strstr(text, needle) != NULL;
    g_free(text);
    return hit;
}

int main(int argc, char **argv)
{
    hipDeviceProp_t prop;
    GstElement *pipe = NULL;
    GstElement *infer = NULL;
    GstElement *display = NULL;
    GstElement *conv = NULL;
    GstElement *osd = NULL;
    GstPad *infer_pad = NULL;
    GstPad *display_pad = NULL;
    GstBus *bus = NULL;
    GstMessage *msg = NULL;
    GError *err = NULL;
    Obs obs;
    int eos = 0;
    char app[512];
    int relink;
    int nvidia_order;
    const char *desc = "videotestsrc num-buffers=8 ! "
                       "video/x-raw,format=NV12,width=160,height=120,framerate=30/1 ! "
                       "nvvideoconvert name=conv ! tee name=t "
                       "t. ! identity name=infer ! fakesink name=infer_sink sync=false async=false "
                       "t. ! nvdsosd name=osd ! capsfilter name=disp ! "
                       "fakesink name=display sync=false async=false";

    gst_init(&argc, &argv);
    memset(&obs, 0, sizeof obs);
    memset(&prop, 0, sizeof prop);

    if (!render_is_7900()) {
        fprintf(stderr, "FAIL /dev/dri/renderD128 is not the RX 7900 XT (pci 744c)\n");
        return 1;
    }
    if (hipGetDeviceProperties(&prop, 0) != hipSuccess || !strstr(prop.name, "7900")) {
        fprintf(stderr, "FAIL HIP device 0 is not the RX 7900 XT (name=%s)\n", prop.name);
        return 1;
    }
    printf("GPU RX 7900 XT hip=\"%s\" arch=%s renderD128\n", prop.name, prop.gcnArchName);
    if (!have_factory("nvvideoconvert") || !have_factory("nvdsosd") || !have_factory("tee")) {
        fprintf(stderr, "FAIL nvvideoconvert, nvdsosd, or tee is missing\n");
        return 1;
    }

    pipe = gst_parse_launch(desc, &err);
    if (!pipe) {
        fprintf(stderr, "FAIL pipeline: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 1;
    }
    conv = gst_bin_get_by_name(GST_BIN(pipe), "conv");
    osd = gst_bin_get_by_name(GST_BIN(pipe), "osd");
    infer = gst_bin_get_by_name(GST_BIN(pipe), "infer");
    display = gst_bin_get_by_name(GST_BIN(pipe), "disp");
    g_object_set(conv, "gpu-id", 0, "nvbuf-memory-type", 2, NULL);
    g_object_set(osd, "process-mode", 1, "gpu-id", 0, NULL);
    {
        GstCaps *sys = gst_caps_from_string("video/x-raw,format=RGBA");
        g_object_set(display, "caps", sys, NULL);
        gst_caps_unref(sys);
    }
    /* Identity rewrites PTS on a writable copy, which drops qdata. The
     * infer branch receives the tee's NVMM buffer on this sink pad. */
    infer_pad = gst_element_get_static_pad(infer, "sink");
    display_pad = gst_element_get_static_pad(display, "sink");
    gst_pad_add_probe(infer_pad, GST_PAD_PROBE_TYPE_BUFFER, infer_probe, &obs, NULL);
    gst_pad_add_probe(display_pad, GST_PAD_PROBE_TYPE_BUFFER, display_probe, &obs, NULL);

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
    printf("infer caps=%s\n", obs.infer_caps[0] ? obs.infer_caps : "(none)");
    printf("display caps=%s\n", obs.display_caps[0] ? obs.display_caps : "(none)");
    printf("EOS %s infer_buffers=%d infer_nvmm=%d infer_device=%d display_buffers=%d "
           "display_sysmem=%d\n",
           eos ? "reached" : "missing", obs.infer_buffers, obs.infer_nvmm, obs.infer_device,
           obs.display_buffers, obs.display_sysmem);
    CHECK(eos, "NVIDIA tee order reaches EOS");
    CHECK(obs.infer_buffers >= NUM_FRAMES, "infer branch received the clip");
    CHECK(obs.infer_nvmm == obs.infer_buffers && obs.infer_buffers > 0,
          "infer branch stays memory:NVMM");
    CHECK(obs.infer_device == obs.infer_buffers, "infer buffers stay on HIP device 0");
    CHECK(obs.display_buffers >= NUM_FRAMES, "display branch received the clip");
    CHECK(obs.display_sysmem == obs.display_buffers && obs.display_buffers > 0,
          "only the display branch converts to system memory");

    g_snprintf(
        app, sizeof app,
        "%s/src/apps/sample_apps/deepstream-appsrc-cuda-test/deepstream_appsrc_cuda_test_app.c",
        MAINSTREAM_REPO_ROOT);
    relink = source_has(app, "streammux, pgie, tee, NULL");
    nvidia_order = source_has(app, "streammux, pgie, nvvidconv2, tee, NULL");
    printf("app re-link %s\n", relink ? "present" : "absent");
    printf("app NVIDIA tee order %s\n", nvidia_order ? "present" : "absent");
    CHECK(!relink, "appsrc CUDA test no longer tees before nvvideoconvert");
    CHECK(nvidia_order, "appsrc CUDA test keeps NVIDIA nvvideoconvert-then-tee order");

done:
    if (msg)
        gst_message_unref(msg);
    if (pipe)
        gst_element_set_state(pipe, GST_STATE_NULL);
    if (infer_pad)
        gst_object_unref(infer_pad);
    if (display_pad)
        gst_object_unref(display_pad);
    if (bus)
        gst_object_unref(bus);
    if (conv)
        gst_object_unref(conv);
    if (osd)
        gst_object_unref(osd);
    if (infer)
        gst_object_unref(infer);
    if (display)
        gst_object_unref(display);
    if (pipe)
        gst_object_unref(pipe);
    if (g_fail) {
        fprintf(stderr, "nvdsosd tee-nvmm: failed (%d)\n", g_fail);
        return 1;
    }
    printf("nvdsosd tee-nvmm: passed\n");
    return 0;
}
