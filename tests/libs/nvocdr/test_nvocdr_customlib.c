/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvocdr_impl.so is the nvdsvideotemplate custom library named by the stock
 * nvOCDR apps (src/apps/tao_apps/configs/app/nvocdr_app_config.yml:
 * customlib-name plus the customlib-props keys ocdnet-engine-path,
 * ocrnet-engine-path and ocrnet-dict-path). Load it through the
 * nvdsvideotemplate loader (customlib.h) and check what the app observes:
 * text painted into a frame comes back as an object on that frame, labelled
 * with the text and boxed around it, using only characters the dictionary
 * allows.
 *
 * The frames are system memory, as on a CPU host. Device-memory frames need a
 * HIP device; without one the library must still return Buffer_Ok.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>

#include "customlib.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define W 960
#define H 360
#define CELL 32
#define X0 64
#define Y0 96

/* The input picture: a 5x7 dot font, bit 4 is the left column. This is the
 * font the stock app's story clip paints (tests/apps/nvocdr_apps). */
static const struct {
    char c;
    unsigned char rows[7];
} k_font[] = {
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
};

static const unsigned char *glyph(char c)
{
    for (size_t i = 0; i < sizeof k_font / sizeof k_font[0]; i++)
        if (k_font[i].c == c)
            return k_font[i].rows;
    return NULL;
}

/* Paints dark text on a light background. bpp 1 is a luma plane, 4 is RGBA. */
static void paint(unsigned char *base, int pitch, int bpp, const char *text)
{
    for (int y = 0; y < H; y++)
        memset(base + (size_t)y * pitch, 235, (size_t)W * bpp);
    int x = X0;
    for (const char *c = text; *c; c++, x += 6 * CELL) {
        const unsigned char *rows = glyph(*c);
        for (int row = 0; row < 7; row++)
            for (int col = 0; col < 5; col++) {
                if (!((rows[row] >> (4 - col)) & 1))
                    continue;
                for (int py = Y0 + row * CELL; py < Y0 + (row + 1) * CELL; py++)
                    memset(base + (size_t)py * pitch + (size_t)(x + col * CELL) * bpp, 16,
                           (size_t)CELL * bpp);
            }
    }
}

typedef struct {
    NvBufSurface surf;
    NvBufSurfaceParams params;
    unsigned char *pixels;
} Frame;

static void frame_free(gpointer data)
{
    Frame *f = data;
    free(f->pixels);
    g_free(f);
}

enum { HAS_SURFACE = 1, HAS_BATCH = 2, HAS_DATA = 4, FULL = 7 };

/* A one-frame batch: NvBufSurface on the "nvbufsurface" qdata and an
 * NvDsBatchMeta with one NvDsFrameMeta, as nvstreammux produces. parts drops
 * pieces for the degraded cases. */
static GstBuffer *make_buffer(NvBufSurfaceMemType mem, NvBufSurfaceColorFormat fmt,
                              const char *text, guint offset, int parts)
{
    int bpp = fmt == NVBUF_COLOR_FORMAT_RGBA ? 4 : 1;
    int pitch = W * bpp + 64;
    Frame *f = g_new0(Frame, 1);
    f->pixels = calloc(1, (size_t)pitch * H + offset);
    paint(f->pixels + offset, pitch, bpp, text);
    f->params.width = W;
    f->params.height = H;
    f->params.pitch = (uint32_t)pitch;
    f->params.colorFormat = fmt;
    f->params.layout = NVBUF_LAYOUT_PITCH;
    f->params.dataPtr = (parts & HAS_DATA) ? f->pixels : NULL;
    f->params.dataSize = (uint32_t)((size_t)pitch * H + offset);
    f->params.planeParams.num_planes = 1;
    f->params.planeParams.width[0] = W;
    f->params.planeParams.height[0] = H;
    f->params.planeParams.pitch[0] = (uint32_t)pitch;
    f->params.planeParams.offset[0] = offset;
    f->params.planeParams.bytesPerPix[0] = (uint32_t)bpp;
    f->surf.batchSize = 1;
    f->surf.numFilled = 1;
    f->surf.memType = mem;
    f->surf.surfaceList = &f->params;

    GstBuffer *buf = gst_buffer_new();
    if (parts & HAS_SURFACE)
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf),
                                  g_quark_from_static_string("nvbufsurface"), f, frame_free);
    else
        frame_free(f);
    if (!(parts & HAS_BATCH))
        return buf;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_frame_width = W;
    frame->source_frame_height = H;
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    meta->meta_type = NVDS_BATCH_GST_META;
    return buf;
}

static NvDsObjectMeta *only_object(GstBuffer *buf, guint *count)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    NvDsFrameMeta *frame = batch->frame_meta_list->data;
    *count = g_list_length(frame->obj_meta_list);
    return frame->obj_meta_list ? frame->obj_meta_list->data : NULL;
}

static int near(float got, int want, int tolerance)
{
    return got >= (float)(want - tolerance) && got <= (float)(want + tolerance);
}

/* The object marks the painted word: its label is the text and its box covers
 * the glyphs to within half a cell on each side. */
static void check_word(GstBuffer *buf, const char *word, const char *what)
{
    guint n = 0;
    NvDsObjectMeta *obj = only_object(buf, &n);
    CHECK(n == 1, what);
    if (!obj)
        return;
    if (strcmp(obj->obj_label, word) != 0)
        fprintf(stderr, "%s: label '%s', want '%s'\n", what, obj->obj_label, word);
    CHECK(strcmp(obj->obj_label, word) == 0, what);
    int len = (int)strlen(word);
    CHECK(near(obj->rect_params.left, X0, CELL / 2), "box left");
    CHECK(near(obj->rect_params.top, Y0, CELL / 2), "box top");
    CHECK(near(obj->rect_params.width, (6 * (len - 1) + 5) * CELL, CELL / 2), "box width");
    CHECK(near(obj->rect_params.height, 7 * CELL, CELL / 2), "box height");
    CHECK(obj->confidence > 0.f && obj->confidence <= 1.f, "confidence in (0, 1]");
}

static int process(NvDsCustomLib *lib, GstBuffer *buf)
{
    return nvds_customlib_process(lib, buf);
}

static void open_lib(NvDsCustomLib *lib, const char *path)
{
    NvDsCustomLibCreateParams params;
    GError *err = NULL;
    memset(&params, 0, sizeof params);
    gboolean ok = nvds_customlib_open(lib, path, &params, &err);
    if (!ok)
        fprintf(stderr, "open %s: %s\n", path, err ? err->message : "?");
    g_clear_error(&err);
    CHECK(ok, "loader opens libnvocdr_impl.so");
    CHECK(lib->process != NULL && lib->destroy != NULL, "C callback ABI");
}

static void test_interface(const char *path)
{
    NvDsCustomLib lib;
    open_lib(&lib, path);
    if (!lib.ctx)
        return;
    /* customlib-props keys from the stock config are accepted. */
    CHECK(nvds_customlib_set_property(&lib, "ocdnet-engine-path", "/nonexistent/ocdnet.engine"),
          "ocdnet-engine-path");
    CHECK(nvds_customlib_set_property(&lib, "ocrnet-engine-path", "/nonexistent/ocrnet.engine"),
          "ocrnet-engine-path");
    CHECK(nvds_customlib_set_property(&lib, "ocrnet-dict-path", ""), "empty dict path");
    CHECK(!nvds_customlib_set_property(&lib, NULL, "x"), "NULL key is rejected");

    char *keys = nvds_customlib_query(&lib);
    CHECK(keys != NULL, "QueryProperties");
    if (keys) {
        CHECK(strstr(keys, "ocdnet-engine-path") != NULL, "query lists ocdnet-engine-path");
        CHECK(strstr(keys, "ocrnet-engine-path") != NULL, "query lists ocrnet-engine-path");
        CHECK(strstr(keys, "ocrnet-dict-path") != NULL, "query lists ocrnet-dict-path");
        g_free(keys);
    }

    NvDsCustomLibCreateParams params;
    memset(&params, 0, sizeof params);
    CHECK(nvds_customlib_set_init_params(&lib, &params), "SetInitParams");
    GstEvent *eos = gst_event_new_eos();
    CHECK(nvds_customlib_handle_event(&lib, eos), "HandleEvent");
    gst_event_unref(eos);

    /* In-place analysis: the format on the other pad is kept (caller owns the
     * returned reference). */
    GstCaps *caps = gst_caps_from_string("video/x-raw(memory:NVMM),format=NV12,width=640");
    GstCaps *got = nvds_customlib_get_compatible_caps(&lib, GST_PAD_SINK, caps, caps);
    CHECK(got && gst_caps_is_equal(got, caps), "compatible caps keep the format");
    if (got)
        gst_caps_unref(got);
    gst_caps_unref(caps);
    CHECK(nvds_customlib_get_compatible_caps(&lib, GST_PAD_SRC, NULL, NULL) == NULL,
          "no other caps -> none");

    /* Missing context or buffer is Buffer_Error. */
    CHECK(lib.process(NULL, NULL) == NVDS_CUSTOM_BUFFER_ERROR, "NULL ctx");
    CHECK(lib.process(lib.ctx, NULL) == NVDS_CUSTOM_BUFFER_ERROR, "NULL buffer");
    nvds_customlib_close(&lib);
}

static void test_reads_text(const char *path)
{
    NvDsCustomLib lib;
    open_lib(&lib, path);
    if (!lib.ctx)
        return;
    struct {
        NvBufSurfaceMemType mem;
        NvBufSurfaceColorFormat fmt;
        const char *what;
    } cases[] = {
        {NVBUF_MEM_SYSTEM, NVBUF_COLOR_FORMAT_NV12, "NV12 system memory"},
        {NVBUF_MEM_SYSTEM, NVBUF_COLOR_FORMAT_RGBA, "RGBA system memory"},
        {NVBUF_MEM_CUDA_UNIFIED, NVBUF_COLOR_FORMAT_NV12, "NV12 unified memory"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        GstBuffer *buf = make_buffer(cases[i].mem, cases[i].fmt, "MA1N", 0, FULL);
        CHECK(process(&lib, buf) == NVDS_CUSTOM_BUFFER_OK, "Buffer_Ok");
        check_word(buf, "MA1N", cases[i].what);
        gst_buffer_unref(buf);
    }
    nvds_customlib_close(&lib);
}

static void test_no_text(const char *path)
{
    NvDsCustomLib lib;
    open_lib(&lib, path);
    if (!lib.ctx)
        return;
    guint n = 0;
    GstBuffer *blank = make_buffer(NVBUF_MEM_SYSTEM, NVBUF_COLOR_FORMAT_NV12, "", 0, FULL);
    CHECK(process(&lib, blank) == NVDS_CUSTOM_BUFFER_OK, "blank Buffer_Ok");
    only_object(blank, &n);
    CHECK(n == 0, "blank frame has no text object");
    gst_buffer_unref(blank);

    /* A single glyph is not a word. */
    GstBuffer *one = make_buffer(NVBUF_MEM_SYSTEM, NVBUF_COLOR_FORMAT_NV12, "A", 0, FULL);
    CHECK(process(&lib, one) == NVDS_CUSTOM_BUFFER_OK, "single glyph Buffer_Ok");
    only_object(one, &n);
    CHECK(n == 0, "single glyph has no text object");
    gst_buffer_unref(one);

    /* A buffer without a surface passes through untouched. */
    GstBuffer *bare =
        make_buffer(NVBUF_MEM_SYSTEM, NVBUF_COLOR_FORMAT_NV12, "MA1N", 0, HAS_BATCH | HAS_DATA);
    CHECK(process(&lib, bare) == NVDS_CUSTOM_BUFFER_OK, "no surface Buffer_Ok");
    only_object(bare, &n);
    CHECK(n == 0, "no surface, no object");
    gst_buffer_unref(bare);

    /* A surface without pixel data passes through untouched. */
    const NvBufSurfaceMemType mems[] = {NVBUF_MEM_SYSTEM, NVBUF_MEM_CUDA_DEVICE};
    for (size_t i = 0; i < 2; i++) {
        GstBuffer *nodata =
            make_buffer(mems[i], NVBUF_COLOR_FORMAT_NV12, "MA1N", 0, HAS_SURFACE | HAS_BATCH);
        CHECK(process(&lib, nodata) == NVDS_CUSTOM_BUFFER_OK, "no data Buffer_Ok");
        only_object(nodata, &n);
        CHECK(n == 0, "no data, no object");
        gst_buffer_unref(nodata);
    }

    /* Without batch meta there is no frame to attach to: still Buffer_Ok. */
    GstBuffer *nometa =
        make_buffer(NVBUF_MEM_SYSTEM, NVBUF_COLOR_FORMAT_NV12, "MA1N", 0, HAS_SURFACE | HAS_DATA);
    CHECK(process(&lib, nometa) == NVDS_CUSTOM_BUFFER_OK, "no batch meta Buffer_Ok");
    CHECK(gst_buffer_get_nvds_batch_meta(nometa) == NULL, "no batch meta invented");
    gst_buffer_unref(nometa);
    nvds_customlib_close(&lib);
}

static void test_dictionary(const char *path)
{
    char dict[] = "/tmp/nvocdr-dict-XXXXXX";
    int fd = mkstemp(dict);
    CHECK(fd >= 0, "mkstemp");
    if (fd < 0)
        return;
    /* character_list: one character per line, CRLF tolerated. */
    const char *allowed = "0\r\n1\n2\n3\n4\n5\n6\n7\n8\n9\nA\nB\nC\nD\nE\nF\nG\nH\nI\nJ\nK\nL\n"
                          "N\nO\nP\nQ\nR\nS\nT\nU\nV\nW\nX\nY\nZ\n";
    CHECK(write(fd, allowed, strlen(allowed)) == (ssize_t)strlen(allowed), "write dict");
    close(fd);

    NvDsCustomLib lib;
    open_lib(&lib, path);
    if (lib.ctx) {
        CHECK(nvds_customlib_set_property(&lib, "ocrnet-dict-path", dict), "dict path");
        GstBuffer *buf = make_buffer(NVBUF_MEM_SYSTEM, NVBUF_COLOR_FORMAT_NV12, "MA1N", 0, FULL);
        CHECK(process(&lib, buf) == NVDS_CUSTOM_BUFFER_OK, "Buffer_Ok");
        guint n = 0;
        NvDsObjectMeta *obj = only_object(buf, &n);
        CHECK(obj != NULL, "text found");
        if (obj) {
            CHECK(strchr(obj->obj_label, 'M') == NULL, "M is not in the dictionary");
            CHECK(strstr(obj->obj_label, "A1N") != NULL, "allowed characters still read");
        }
        gst_buffer_unref(buf);

        /* A dictionary path that does not exist allows every character. */
        CHECK(nvds_customlib_set_property(&lib, "ocrnet-dict-path", "/nonexistent/dict"),
              "missing dict path");
        buf = make_buffer(NVBUF_MEM_SYSTEM, NVBUF_COLOR_FORMAT_NV12, "MA1N", 0, FULL);
        CHECK(process(&lib, buf) == NVDS_CUSTOM_BUFFER_OK, "Buffer_Ok");
        check_word(buf, "MA1N", "missing dictionary allows all");
        gst_buffer_unref(buf);
        nvds_customlib_close(&lib);
    }
    unlink(dict);
}

/* Device-memory frames are copied to the host first. Without a device the
 * copy fails: the frame passes through as Buffer_Ok with no object. */
static void test_device_memory(const char *path)
{
    NvDsCustomLib lib;
    open_lib(&lib, path);
    if (!lib.ctx)
        return;
    const guint offsets[] = {0, 128};
    for (size_t i = 0; i < 2; i++) {
        GstBuffer *buf =
            make_buffer(NVBUF_MEM_CUDA_DEVICE, NVBUF_COLOR_FORMAT_RGBA, "MA1N", offsets[i], FULL);
        CHECK(process(&lib, buf) == NVDS_CUSTOM_BUFFER_OK, "device frame Buffer_Ok");
        guint n = 0;
        NvDsObjectMeta *obj = only_object(buf, &n);
        if (obj)
            check_word(buf, "MA1N", "device frame");
        else
            printf("device frame %zu: not readable on this host (no HIP device)\n", i);
        gst_buffer_unref(buf);
    }
    nvds_customlib_close(&lib);
}

/* Device frames whose plane description leaves fields unset or out of range,
 * read the way nvbufsurface.h defines them: no pitch means rows of width
 * pixels, and an RGBA plane holds four bytes per pixel. Without a HIP device
 * the copy fails and the frame passes through as Buffer_Ok with no object. */
static void test_device_layout(const char *path)
{
    NvDsCustomLib lib;
    open_lib(&lib, path);
    if (!lib.ctx)
        return;
    enum { NO_PITCH, BPP_OUT_OF_RANGE, RGBA_NO_BPP };
    const struct {
        int kind;
        NvBufSurfaceColorFormat fmt;
        const char *what;
    } cases[] = {
        {NO_PITCH, NVBUF_COLOR_FORMAT_NV12, "device frame without pitch"},
        {BPP_OUT_OF_RANGE, NVBUF_COLOR_FORMAT_NV12, "device frame, bytesPerPix out of range"},
        {RGBA_NO_BPP, NVBUF_COLOR_FORMAT_RGBA, "RGBA device frame without bytesPerPix"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        GstBuffer *buf = make_buffer(NVBUF_MEM_CUDA_DEVICE, cases[i].fmt, "MA1N", 0, FULL);
        Frame *f = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                             g_quark_from_static_string("nvbufsurface"));
        if (cases[i].kind == NO_PITCH) {
            f->params.pitch = 0;
            f->params.planeParams.pitch[0] = 0;
            paint(f->pixels, W, 1, "MA1N");
        }
        else if (cases[i].kind == BPP_OUT_OF_RANGE) {
            f->params.planeParams.bytesPerPix[0] = 0x80000000u;
        }
        else {
            f->params.planeParams.bytesPerPix[0] = 0;
        }
        CHECK(process(&lib, buf) == NVDS_CUSTOM_BUFFER_OK, cases[i].what);
        guint n = 0;
        if (only_object(buf, &n))
            check_word(buf, "MA1N", cases[i].what);
        else
            printf("%s: not readable on this host (no HIP device)\n", cases[i].what);
        gst_buffer_unref(buf);
    }
    nvds_customlib_close(&lib);
}

/* Host-readable frames (system and unified memory) with the same unset or
 * out-of-range plane fields read the way nvbufsurface.h defines them, as the
 * device path does: no pitch means rows of width pixels, an RGBA plane holds
 * four bytes per pixel, and a bytesPerPix that is not a pixel size is not
 * used. These run on any host. */
static void test_host_layout(const char *path)
{
    NvDsCustomLib lib;
    open_lib(&lib, path);
    if (!lib.ctx)
        return;
    enum { NO_PITCH, BPP_OUT_OF_RANGE, RGBA_NO_BPP };
    const NvBufSurfaceMemType mems[] = {NVBUF_MEM_SYSTEM, NVBUF_MEM_CUDA_UNIFIED};
    const struct {
        int kind;
        NvBufSurfaceColorFormat fmt;
        const char *what;
    } cases[] = {
        {NO_PITCH, NVBUF_COLOR_FORMAT_NV12, "host frame without pitch"},
        {BPP_OUT_OF_RANGE, NVBUF_COLOR_FORMAT_NV12, "host frame, bytesPerPix out of range"},
        {RGBA_NO_BPP, NVBUF_COLOR_FORMAT_RGBA, "RGBA host frame without bytesPerPix"},
    };
    for (size_t m = 0; m < sizeof mems / sizeof mems[0]; m++)
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            GstBuffer *buf = make_buffer(mems[m], cases[i].fmt, "MA1N", 0, FULL);
            Frame *f = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                                 g_quark_from_static_string("nvbufsurface"));
            if (cases[i].kind == NO_PITCH) {
                f->params.pitch = 0;
                f->params.planeParams.pitch[0] = 0;
                paint(f->pixels, W, 1, "MA1N");
            }
            else if (cases[i].kind == BPP_OUT_OF_RANGE) {
                f->params.planeParams.bytesPerPix[0] = 0x80000000u;
            }
            else {
                f->params.planeParams.bytesPerPix[0] = 0;
            }
            CHECK(process(&lib, buf) == NVDS_CUSTOM_BUFFER_OK, cases[i].what);
            check_word(buf, "MA1N", cases[i].what);
            gst_buffer_unref(buf);
        }
    nvds_customlib_close(&lib);
}

/* NvDsBatchMeta.frame_meta_list is a public GList. When its first entry is
 * not an NvDsFrameMeta (NULL, or an application's own meta) there is no
 * frame to attach the text to: Buffer_Ok, and the entry is not written. */
static void test_first_entry_not_a_frame(const char *path)
{
    NvDsCustomLib lib;
    open_lib(&lib, path);
    if (!lib.ctx)
        return;
    /* Sized like a frame meta so a write past its NvDsBaseMeta is seen. */
    gsize size = sizeof(NvDsFrameMeta);
    unsigned char *foreign = g_malloc0(size);
    ((NvDsBaseMeta *)foreign)->meta_type = (NvDsMetaType)(NVDS_START_USER_META + 1);
    void *entries[] = {NULL, foreign};
    for (size_t i = 0; i < 2; i++) {
        GstBuffer *buf = make_buffer(NVBUF_MEM_SYSTEM, NVBUF_COLOR_FORMAT_NV12, "MA1N", 0, FULL);
        NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
        batch->frame_meta_list = g_list_prepend(batch->frame_meta_list, entries[i]);
        CHECK(process(&lib, buf) == NVDS_CUSTOM_BUFFER_OK, "first entry not a frame: Buffer_Ok");
        batch->frame_meta_list = g_list_remove(batch->frame_meta_list, entries[i]);
        guint n = 9;
        only_object(buf, &n);
        CHECK(n == 0, "no object attached elsewhere");
        gst_buffer_unref(buf);
    }
    gboolean untouched = TRUE;
    for (gsize k = sizeof(NvDsBaseMeta); k < size; k++)
        untouched = untouched && foreign[k] == 0;
    CHECK(untouched, "the application's meta is not written as a frame");
    g_free(foreign);
    nvds_customlib_close(&lib);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s libnvocdr_impl.so\n", argv[0]);
        return 2;
    }
    gst_init(NULL, NULL);
    test_interface(argv[1]);
    test_reads_text(argv[1]);
    test_no_text(argv[1]);
    test_dictionary(argv[1]);
    test_device_memory(argv[1]);
    test_device_layout(argv[1]);
    test_host_layout(argv[1]);
    test_first_entry_not_a_frame(argv[1]);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvocdr customlib: ok\n");
    return 0;
}
