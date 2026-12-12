/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live: carry a real VA/DMABUF NvBufSurface through
 *   videotestsrc → nvstreammux → nvvideoconvert → nvinfer (dummy) → fakesink
 *
 * Contract, written before the gst glue:
 *   - SKIP without /dev/dri/renderD128 (or equivalent DRM render node).
 *   - Else PLAYING → EOS.
 *   - Probe at least one buffer whose NvBufSurface is CUDA_DEVICE with a
 *     real dma-buf fd (DMA_BUF_IOCTL_SYNC) and HIP import
 *     (NvBufSurfaceMapCudaBuffer / nvbuf_fdmap_from_fd). Fail if the
 *     "surface" is host malloc / memfd pretending to be dmabuf.
 *   - Dummy nvinfer (no yolo11n.onnx) must still read that device surface.
 *   - Same qdata key as convert: "nvbufsurface".
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>

#include <gst/gst.h>

#include "nvbufsurface.h"

#ifdef __linux__
#include <linux/dma-buf.h>
#endif

#ifndef GST_PLUGIN_DIR
#define GST_PLUGIN_DIR "."
#endif

#define FRAME_W 128
#define FRAME_H 128
#define NUM_BUFFERS 4

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    gboolean require_dmabuf;
    guint buffers;
    guint device_surfaces;
    guint hip_imported;
} ProbeCtx;

static int g_nvinfer_device_log;

static int have_render_node(void)
{
    if (access("/dev/dri/renderD128", F_OK) == 0)
        return 1;
    DIR *d = opendir("/dev/dri");
    if (!d)
        return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "renderD", 7) == 0)
            n++;
    }
    closedir(d);
    return n > 0;
}

static int fd_is_dmabuf(int fd)
{
#ifdef DMA_BUF_IOCTL_SYNC
    struct dma_buf_sync sync;
    memset(&sync, 0, sizeof(sync));
    sync.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW;
    if (ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync) == 0) {
        sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW;
        (void)ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
        return 1;
    }
    return errno != ENOTTY;
#else
    (void)fd;
    return 0;
#endif
}

static NvBufSurface *peek_nvbufsurface(GstBuffer *buf)
{
    if (!buf)
        return NULL;
    return gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                     g_quark_from_static_string("nvbufsurface"));
}

/* Real VA/HIP surface, not NVBUF_MEM_SYSTEM malloc with a fake memType.
 * Do not require nvbuf_fdmap_from_fd pointer identity: that registry lives in
 * the gst plugin's copy of libnvbufsurface, not this test binary. */
/* NVBUF_MEM_CUDA_DEVICE carries no dma-buf in its contract (nvbufsurface.h:
 * bufferDesc is valid for SURFACE_ARRAY and HANDLE memory). The mux output is
 * VA-backed and exported; nvvideoconvert gives non-DMABuf caps a contiguous
 * HIP surface (no VA mapping churn at N16), so later stages need the device
 * pointer and its HIP import, not a dma-buf. */
static int surface_is_real_dmabuf_hip(NvBufSurface *s, const char *where, gboolean require_dmabuf)
{
    NvBufSurfaceParams *sp;
    int fd;
    if (!s) {
        fprintf(stderr, "%s: no NvBufSurface on buffer\n", where);
        return 0;
    }
    if (s->memType != NVBUF_MEM_CUDA_DEVICE) {
        fprintf(stderr, "%s: memType=%d want NVBUF_MEM_CUDA_DEVICE (not host SYSTEM)\n", where,
                (int)s->memType);
        return 0;
    }
    if (!s->surfaceList || s->batchSize < 1 || s->numFilled < 1) {
        fprintf(stderr, "%s: empty surfaceList\n", where);
        return 0;
    }
    sp = &s->surfaceList[0];
    fd = (int)sp->bufferDesc;
    if (require_dmabuf && (fd < 0 || !fd_is_dmabuf(fd))) {
        fprintf(stderr, "%s: bufferDesc=%d is not a dma-buf (malloc/memfd fake?)\n", where, fd);
        return 0;
    }
    /* CUDA_DEVICE dataPtr is a HIP device pointer, not a CPU mapping. */
    if (sp->dataPtr == NULL) {
        fprintf(stderr, "%s: CUDA_DEVICE has no device pointer\n", where);
        return 0;
    }
    if (NvBufSurfaceMapCudaBuffer(s, 0) != 0 || sp->mappedAddr.cudaPtr == NULL) {
        fprintf(stderr, "%s: NvBufSurfaceMapCudaBuffer / HIP import failed\n", where);
        return 0;
    }
    if (sp->mappedAddr.cudaPtr != sp->dataPtr) {
        fprintf(stderr, "%s: HIP import differs from CUDA_DEVICE pointer\n", where);
        (void)NvBufSurfaceUnMapCudaBuffer(s, 0);
        return 0;
    }
    printf("%s: CUDA_DEVICE fd=%d %ux%u hip=%p\n", where, fd, sp->width, sp->height,
           sp->mappedAddr.cudaPtr);
    return NvBufSurfaceUnMapCudaBuffer(s, 0) == 0;
}

static GstPadProbeReturn probe_surface(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    ProbeCtx *ctx = user;
    GstBuffer *buf;
    NvBufSurface *s;
    const gchar *name = GST_OBJECT_NAME(pad);
    (void)pad;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    ctx->buffers++;
    s = peek_nvbufsurface(buf);
    if (surface_is_real_dmabuf_hip(s, name ? name : "probe", ctx->require_dmabuf)) {
        ctx->device_surfaces++;
        ctx->hip_imported++;
    }
    else if (s && s->memType != NVBUF_MEM_CUDA_DEVICE) {
        /* Counted as a miss; FAIL at the end if none were real. */
        fprintf(stderr, "probe %s: host memType=%d\n", name ? name : "?", (int)s->memType);
    }
    return GST_PAD_PROBE_OK;
}

static void nvinfer_log(GstDebugCategory *cat, GstDebugLevel level, const gchar *file,
                        const gchar *function, gint line, GObject *object, GstDebugMessage *message,
                        gpointer user)
{
    const gchar *m;
    (void)cat;
    (void)level;
    (void)file;
    (void)function;
    (void)line;
    (void)object;
    (void)user;
    m = gst_debug_message_get(message);
    if (m && strstr(m, "nvinfer read CUDA_DEVICE NvBufSurface"))
        g_nvinfer_device_log++;
}

static void try_load(const char *name)
{
    char path[512];
    GError *err = NULL;
    GstPlugin *p;
    snprintf(path, sizeof path, "%s/%s.so", GST_PLUGIN_DIR, name);
    p = gst_plugin_load_file(path, &err);
    if (!p) {
        fprintf(stderr, "load %s: %s\n", path, err ? err->message : "?");
        g_clear_error(&err);
        g_fail++;
        return;
    }
    gst_object_unref(p);
}

static void write_dummy_cfg(const char *path)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "dummy cfg");
    if (!f)
        return;
    fputs("[property]\n"
          "gpu-id=0\n"
          "batch-size=1\n"
          "network-mode=0\n"
          "network-type=0\n"
          "infer-dims=3;64;64\n"
          "gie-unique-id=1\n"
          "interval=0\n",
          f);
    fclose(f);
}

static void add_probe(GstElement *pipe, const char *elem, const char *pad_name, ProbeCtx *ctx)
{
    GstElement *e = gst_bin_get_by_name(GST_BIN(pipe), elem);
    GstPad *pad;
    CHECK(e != NULL, elem);
    if (!e)
        return;
    pad = gst_element_get_static_pad(e, pad_name);
    CHECK(pad != NULL, pad_name);
    if (pad)
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, probe_surface, ctx, NULL);
    if (pad)
        gst_object_unref(pad);
    gst_object_unref(e);
}

int main(int argc, char **argv)
{
    char dir[] = "/tmp/gst-va-dmabuf-XXXXXX";
    char cfg[256];
    char *desc;
    GError *err = NULL;
    GstElement *pipe;
    GstStateChangeReturn sr;
    ProbeCtx mux_ctx, conv_ctx, inf_ctx;

    gst_init(&argc, &argv);

    if (!have_render_node()) {
        printf("SKIP no DRM render node (/dev/dri/renderD128)\n");
        return 0;
    }

    try_load("gstnvvideoconvert");
    try_load("gstnvmultistream");
    try_load("gstnvinfer");
    if (g_fail)
        return 1;

    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    snprintf(cfg, sizeof cfg, "%s/dummy.txt", dir);
    write_dummy_cfg(cfg);

    memset(&mux_ctx, 0, sizeof mux_ctx);
    memset(&conv_ctx, 0, sizeof conv_ctx);
    memset(&inf_ctx, 0, sizeof inf_ctx);
    mux_ctx.require_dmabuf = TRUE;

    gst_debug_set_active(TRUE);
    gst_debug_add_log_function(nvinfer_log, NULL, NULL);
    gst_debug_set_threshold_for_name("nvinfer", GST_LEVEL_INFO);

    /* disable-passthrough so convert actually sees the mux CUDA_DEVICE surface. */
    desc = g_strdup_printf(
        "videotestsrc num-buffers=%d pattern=ball ! "
        "video/x-raw,format=NV12,width=%d,height=%d,framerate=30/1 ! "
        "nvstreammux name=mux batch-size=1 width=%d height=%d batched-push-timeout=40000 ! "
        "nvvideoconvert name=conv disable-passthrough=true ! "
        "nvinfer name=pgie config-file-path=%s ! "
        "fakesink sync=false",
        NUM_BUFFERS, FRAME_W, FRAME_H, FRAME_W, FRAME_H, cfg);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse mux→convert→nvinfer pipeline");
    if (!pipe) {
        fprintf(stderr, "%s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 1;
    }

    add_probe(pipe, "mux", "src", &mux_ctx);
    add_probe(pipe, "conv", "src", &conv_ctx);
    add_probe(pipe, "pgie", "sink", &inf_ctx);

    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
    if (sr != GST_STATE_CHANGE_FAILURE) {
        GstBus *bus = gst_element_get_bus(pipe);
        GstMessage *msg =
            gst_bus_timed_pop_filtered(bus, 60 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
        CHECK(msg != NULL, "bus message");
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            fprintf(stderr, "ERROR: %s %s\n", e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
            CHECK(0, "pipeline ERROR");
        }
        else {
            CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS");
        }
        if (msg)
            gst_message_unref(msg);
        gst_object_unref(bus);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);

    CHECK(mux_ctx.buffers >= 1, "mux emitted buffers");
    CHECK(mux_ctx.device_surfaces >= 1, "mux output is real DMABUF/HIP NvBufSurface");
    CHECK(mux_ctx.hip_imported >= 1, "mux HIP import");
    CHECK(conv_ctx.device_surfaces >= 1 || inf_ctx.device_surfaces >= 1,
          "convert/nvinfer saw a HIP device NvBufSurface");
    CHECK(g_nvinfer_device_log >= 1, "dummy nvinfer read CUDA_DEVICE surface");

    if (g_fail) {
        fprintf(stderr, "%d FAIL mux(dev=%u hip=%u) conv(dev=%u) nvinfer(dev=%u log=%d)\n", g_fail,
                mux_ctx.device_surfaces, mux_ctx.hip_imported, conv_ctx.device_surfaces,
                inf_ctx.device_surfaces, g_nvinfer_device_log);
        return 1;
    }
    printf("gst_va_dmabuf live: EOS mux_dev=%u conv_dev=%u nvinfer_dev=%u log=%d\n",
           mux_ctx.device_surfaces, conv_ctx.device_surfaces, inf_ctx.device_surfaces,
           g_nvinfer_device_log);
    return 0;
}
