/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Failure-path tests for portable nvImageCodec. The implementation is built
 * into this test so its libtiff client callbacks can be called directly, and
 * the link wraps (-Wl,--wrap=...) the allocator, stdio, libjpeg-turbo,
 * libtiff and GStreamer entry points it calls. Each wrapper passes through
 * until armed; an armed wrapper fails its Nth call the way the library
 * documents a failure (NULL, -1, FALSE, GST_STATE_CHANGE_FAILURE, a non-OK
 * GstFlowReturn). No GPU, VA or HIP device is faked.
 *
 * Expected results follow nvimgcodec.h and the nvImageCodec status names: a
 * missing codec plugin is MISSED_DEPENDENCIES, a failure inside a present
 * codec is EXECUTION_FAILED, the automatic JPEG backend falls back from
 * libjpeg-turbo to a GStreamer decoder/encoder, and a forced backend does
 * not. Every failed call leaves an empty image or a NULL/0 output and frees
 * what it allocated (malloc/free balance is counted).
 */
#include "nvimgcodec.c"

#include <errno.h>
#include <unistd.h>

#ifndef NVIMGCODEC_FIXTURE_DIR
#define NVIMGCODEC_FIXTURE_DIR "."
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- fault switchboard -------------------------------------------------- */

/* volatile: the compiler may assume malloc/realloc/free leave globals alone,
 * which these wrappers do not. */
static const char *volatile g_fault_fn;
static volatile int g_fault_nth;
static volatile int g_fault_calls;
static volatile int g_fault_hits;
static volatile long g_live; /* malloc/realloc results minus frees, this TU only */

static void arm(const char *fn, int nth)
{
    g_fault_fn = fn;
    g_fault_nth = nth;
    g_fault_calls = 0;
    g_fault_hits = 0;
}

static int disarm(void)
{
    int hits = g_fault_hits;
    g_fault_fn = NULL;
    return hits;
}

/* A second function that fails on every call while it is set. */
static const char *volatile g_fault_fn2;

static int fault(const char *fn)
{
    if (g_fault_fn2 && strcmp(g_fault_fn2, fn) == 0)
        return 1;
    if (!g_fault_fn || strcmp(g_fault_fn, fn) != 0)
        return 0;
    if (++g_fault_calls != g_fault_nth)
        return 0;
    g_fault_hits++;
    return 1;
}

void *__real_malloc(size_t n);
void *__real_realloc(void *p, size_t n);
void __real_free(void *p);
int __real_fseek(FILE *fp, long off, int whence);
size_t __real_fread(void *buf, size_t size, size_t n, FILE *fp);

void *__wrap_malloc(size_t n)
{
    void *p;
    if (fault("malloc"))
        return NULL;
    p = __real_malloc(n);
    if (p)
        g_live++;
    return p;
}

void *__wrap_realloc(void *old, size_t n)
{
    void *p;
    if (fault("realloc"))
        return NULL;
    p = __real_realloc(old, n);
    if (p && !old)
        g_live++;
    return p;
}

void __wrap_free(void *p)
{
    if (p)
        g_live--;
    __real_free(p);
}

int __wrap_fseek(FILE *fp, long off, int whence)
{
    if (fault("fseek")) {
        errno = EIO;
        return -1;
    }
    return __real_fseek(fp, off, whence);
}

size_t __wrap_fread(void *buf, size_t size, size_t n, FILE *fp)
{
    if (fault("fread"))
        return 0;
    return __real_fread(buf, size, n, fp);
}

#ifdef MAINSTREAM_HAVE_TURBOJPEG
tjhandle __real_tjInitDecompress(void);
int __real_tjDecompress2(tjhandle h, const unsigned char *src, unsigned long len,
                         unsigned char *dst, int w, int pitch, int ht, int pf, int flags);

tjhandle __wrap_tjInitDecompress(void)
{
    if (fault("tjInitDecompress"))
        return NULL;
    return __real_tjInitDecompress();
}

int __wrap_tjDecompress2(tjhandle h, const unsigned char *src, unsigned long len,
                         unsigned char *dst, int w, int pitch, int ht, int pf, int flags)
{
    if (fault("tjDecompress2"))
        return -1;
    return __real_tjDecompress2(h, src, len, dst, w, pitch, ht, pf, flags);
}

#if TURBOJPEG_VERSION_NUMBER >= 3000000
tjhandle __real_tj3Init(int init_type);
int __real_tj3Compress8(tjhandle h, const unsigned char *src, int w, int pitch, int ht, int pf,
                        unsigned char **jpeg, size_t *len);

tjhandle __wrap_tj3Init(int init_type)
{
    if (fault("tjInitCompress"))
        return NULL;
    return __real_tj3Init(init_type);
}

/* libjpeg-turbo 3.2 turns tj3Init() into a macro over tj3InitVersion(). */
#ifdef tj3Init
tjhandle __real_tj3InitVersion(int init_type, int api_version);
tjhandle __wrap_tj3InitVersion(int init_type, int api_version);
tjhandle __wrap_tj3InitVersion(int init_type, int api_version)
{
    if (fault("tjInitCompress"))
        return NULL;
    return __real_tj3InitVersion(init_type, api_version);
}
#endif

/* Fails after libjpeg-turbo allocated the output, as a late error would. */
int __wrap_tj3Compress8(tjhandle h, const unsigned char *src, int w, int pitch, int ht, int pf,
                        unsigned char **jpeg, size_t *len)
{
    int rc = __real_tj3Compress8(h, src, w, pitch, ht, pf, jpeg, len);
    return fault("tjCompress") ? -1 : rc;
}
#else
tjhandle __real_tjInitCompress(void);
int __real_tjCompress2(tjhandle h, const unsigned char *src, int w, int pitch, int ht, int pf,
                       unsigned char **jpeg, unsigned long *len, int subsamp, int q, int flags);

tjhandle __wrap_tjInitCompress(void)
{
    if (fault("tjInitCompress"))
        return NULL;
    return __real_tjInitCompress();
}

/* Fails after libjpeg-turbo allocated the output, as a late error would. */
int __wrap_tjCompress2(tjhandle h, const unsigned char *src, int w, int pitch, int ht, int pf,
                       unsigned char **jpeg, unsigned long *len, int subsamp, int q, int flags)
{
    int rc = __real_tjCompress2(h, src, w, pitch, ht, pf, jpeg, len, subsamp, q, flags);
    return fault("tjCompress") ? -1 : rc;
}
#endif
#endif

#ifdef MAINSTREAM_HAVE_TIFF
TIFF *__real_TIFFClientOpen(const char *name, const char *mode, thandle_t h, TIFFReadWriteProc rd,
                            TIFFReadWriteProc wr, TIFFSeekProc sk, TIFFCloseProc cl,
                            TIFFSizeProc sz, TIFFMapFileProc mp, TIFFUnmapFileProc um);
int __real_TIFFWriteScanline(TIFF *tif, void *buf, uint32_t row, uint16_t sample);

TIFF *__wrap_TIFFClientOpen(const char *name, const char *mode, thandle_t h, TIFFReadWriteProc rd,
                            TIFFReadWriteProc wr, TIFFSeekProc sk, TIFFCloseProc cl,
                            TIFFSizeProc sz, TIFFMapFileProc mp, TIFFUnmapFileProc um)
{
    if (fault("TIFFClientOpen"))
        return NULL;
    return __real_TIFFClientOpen(name, mode, h, rd, wr, sk, cl, sz, mp, um);
}

int __wrap_TIFFWriteScanline(TIFF *tif, void *buf, uint32_t row, uint16_t sample)
{
    if (fault("TIFFWriteScanline"))
        return -1;
    return __real_TIFFWriteScanline(tif, buf, row, sample);
}
#endif

#ifdef MAINSTREAM_HAVE_GST_JPEG
static const char *g_deny[8];
static GstVideoMeta g_meta;

static void deny(const char *a, const char *b, const char *c)
{
    memset(g_deny, 0, sizeof g_deny);
    g_deny[0] = a;
    g_deny[1] = b;
    g_deny[2] = c;
}

GstElementFactory *__real_gst_element_factory_find(const gchar *name);
GstElement *__real_gst_parse_launch(const gchar *desc, GError **err);
GstElement *__real_gst_bin_get_by_name(GstBin *bin, const gchar *name);
GstStateChangeReturn __real_gst_element_set_state(GstElement *e, GstState s);
GstBuffer *__real_gst_buffer_new_allocate(GstAllocator *a, gsize n, GstAllocationParams *p);
gboolean __real_gst_buffer_map(GstBuffer *b, GstMapInfo *m, GstMapFlags f);
GstFlowReturn __real_gst_app_src_push_buffer(GstAppSrc *src, GstBuffer *b);
GstFlowReturn __real_gst_app_src_end_of_stream(GstAppSrc *src);
GstSample *__real_gst_app_sink_try_pull_sample(GstAppSink *sink, GstClockTime t);
GstCaps *__real_gst_sample_get_caps(GstSample *s);
GstVideoMeta *__real_gst_buffer_get_video_meta(GstBuffer *b);
gboolean __real_gst_video_info_set_format(GstVideoInfo *info, GstVideoFormat f, guint w, guint h);

/* A plugin that is not installed has no factory. */
GstElementFactory *__wrap_gst_element_factory_find(const gchar *name)
{
    size_t i;
    for (i = 0; i < sizeof g_deny / sizeof g_deny[0]; i++)
        if (g_deny[i] && strcmp(g_deny[i], name) == 0)
            return NULL;
    return __real_gst_element_factory_find(name);
}

GstElement *__wrap_gst_parse_launch(const gchar *desc, GError **err)
{
    if (fault("gst_parse_launch")) {
        g_set_error_literal(err, GST_PARSE_ERROR, GST_PARSE_ERROR_SYNTAX, "injected");
        return NULL;
    }
    return __real_gst_parse_launch(desc, err);
}

GstElement *__wrap_gst_bin_get_by_name(GstBin *bin, const gchar *name)
{
    if (fault("gst_bin_get_by_name"))
        return NULL;
    return __real_gst_bin_get_by_name(bin, name);
}

GstStateChangeReturn __wrap_gst_element_set_state(GstElement *e, GstState s)
{
    if (s == GST_STATE_PLAYING && fault("gst_element_set_state"))
        return GST_STATE_CHANGE_FAILURE;
    return __real_gst_element_set_state(e, s);
}

GstBuffer *__wrap_gst_buffer_new_allocate(GstAllocator *a, gsize n, GstAllocationParams *p)
{
    if (fault("gst_buffer_new_allocate"))
        return NULL;
    return __real_gst_buffer_new_allocate(a, n, p);
}

gboolean __wrap_gst_buffer_map(GstBuffer *b, GstMapInfo *m, GstMapFlags f)
{
    gboolean ok;
    if (fault("gst_buffer_map"))
        return FALSE;
    ok = __real_gst_buffer_map(b, m, f);
    /* A short mapping: fewer bytes than any encoded image. */
    if (ok && fault("gst_buffer_map_short"))
        m->size = 2;
    return ok;
}

/* appsrc takes the buffer even when it refuses it. */
GstFlowReturn __wrap_gst_app_src_push_buffer(GstAppSrc *src, GstBuffer *b)
{
    if (fault("gst_app_src_push_buffer")) {
        gst_buffer_unref(b);
        return GST_FLOW_FLUSHING;
    }
    return __real_gst_app_src_push_buffer(src, b);
}

GstFlowReturn __wrap_gst_app_src_end_of_stream(GstAppSrc *src)
{
    if (fault("gst_app_src_end_of_stream"))
        return GST_FLOW_FLUSHING;
    return __real_gst_app_src_end_of_stream(src);
}

GstSample *__wrap_gst_app_sink_try_pull_sample(GstAppSink *sink, GstClockTime t)
{
    if (fault("gst_app_sink_try_pull_sample"))
        return NULL;
    return __real_gst_app_sink_try_pull_sample(sink, t);
}

GstCaps *__wrap_gst_sample_get_caps(GstSample *s)
{
    if (fault("gst_sample_get_caps"))
        return NULL;
    return __real_gst_sample_get_caps(s);
}

/* A decoder that attaches GstVideoMeta: the armed stride is reported. */
GstVideoMeta *__wrap_gst_buffer_get_video_meta(GstBuffer *b)
{
    if (fault("video_meta"))
        return &g_meta;
    return __real_gst_buffer_get_video_meta(b);
}

gboolean __wrap_gst_video_info_set_format(GstVideoInfo *info, GstVideoFormat f, guint w, guint h)
{
    if (fault("gst_video_info_set_format"))
        return FALSE;
    return __real_gst_video_info_set_format(info, f, w, h);
}
#endif

/* ---- helpers ------------------------------------------------------------ */

static unsigned char *load(const char *name, size_t *len)
{
    char path[1024];
    FILE *fp;
    unsigned char *buf;
    long sz;

    snprintf(path, sizeof path, "%s/%s", NVIMGCODEC_FIXTURE_DIR, name);
    fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    fseek(fp, 0, SEEK_END);
    sz = ftell(fp);
    rewind(fp);
    buf = malloc((size_t)sz);
    if (buf && fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        buf = NULL;
    }
    fclose(fp);
    *len = (size_t)sz;
    return buf;
}

#ifdef MAINSTREAM_HAVE_TURBOJPEG
/* A copy whose headers are intact and whose entropy-coded data after SOS is
 * all 0xFF, which libjpeg-turbo rejects ("premature end of data segment"). */
static unsigned char *scan_corrupted(const unsigned char *jpeg, size_t len)
{
    unsigned char *c;
    size_t i, data = 0;
    for (i = 2; i + 3 < len; i++) {
        if (jpeg[i] == 0xff && jpeg[i + 1] == 0xda) {
            data = i + 2 + (((size_t)jpeg[i + 2] << 8) | jpeg[i + 3]);
            break;
        }
    }
    if (!data || data + 2 >= len)
        return NULL;
    c = malloc(len);
    if (!c)
        return NULL;
    memcpy(c, jpeg, len);
    memset(c + data, 0xff, len - 2 - data);
    return c;
}
#endif

static int empty(const NvImgCodecImage *img)
{
    return img->data == NULL && img->width == 0 && img->height == 0 && img->nbytes == 0;
}

/* Decode with fault `fn`/`nth` armed; check status, emptiness and balance. */
static void decode_fault(const char *what, const unsigned char *bytes, size_t len, int format,
                         const char *fn, int nth, int expect)
{
    NvImgCodecImage img;
    long live = g_live;
    int st;

    memset(&img, 0xa5, sizeof img);
    arm(fn, nth);
    st = format ? nvimgcodec_decode_mem_format(bytes, len, format, &img)
                : nvimgcodec_decode_mem(bytes, len, &img);
    if (disarm() != (nth ? 1 : 0)) {
        fprintf(stderr, "FAIL %s: fault %s#%d never fired\n", what, fn, nth);
        g_fail++;
    }
    if (st != expect) {
        fprintf(stderr, "FAIL %s: status %d, expected %d\n", what, st, expect);
        g_fail++;
    }
    if (expect == NVIMGCODEC_STATUS_SUCCESS) {
        CHECK(img.data && img.width > 0 && img.height > 0 && img.channels == 3, what);
        nvimgcodec_image_reset(&img);
    }
    else {
        CHECK(empty(&img), what);
    }
    CHECK(g_live == live, what);
}

static void encode_fault(const char *what, int format, const char *fn, int nth, int expect)
{
    unsigned char rgb[32 * 24 * 3];
    unsigned char *out = (unsigned char *)rgb; /* must be overwritten */
    size_t out_len = 123;
    long live = g_live;
    int st;
    size_t i;

    for (i = 0; i < sizeof rgb; i++)
        rgb[i] = (unsigned char)(i * 7);
    arm(fn, nth);
    st = format ? nvimgcodec_encode_rgb_format(rgb, 32, 24, 0, format, &out, &out_len)
                : nvimgcodec_encode_rgb(rgb, 32, 24, 0, 90, &out, &out_len);
    if (disarm() != (nth ? 1 : 0)) {
        fprintf(stderr, "FAIL %s: fault %s#%d never fired\n", what, fn, nth);
        g_fail++;
    }
    if (st != expect) {
        fprintf(stderr, "FAIL %s: status %d, expected %d\n", what, st, expect);
        g_fail++;
    }
    if (expect == NVIMGCODEC_STATUS_SUCCESS) {
        CHECK(out && out_len > 4, what);
        nvimgcodec_free(out);
    }
    else {
        CHECK(out == NULL && out_len == 0, what);
    }
    CHECK(g_live == live, what);
}

/* ---- file input --------------------------------------------------------- */

static void test_file_faults(void)
{
    static const char *fns[] = {"fseek", "fread", "malloc"};
    NvImgCodecImage img;
    size_t i;

    for (i = 0; i < 3; i++) {
        long live = g_live;
        int st;
        memset(&img, 0, sizeof img);
        arm(fns[i], 1);
        st = nvimgcodec_decode_file(NVIMGCODEC_FIXTURE_DIR "/rgb_32x24.jpg", &img);
        CHECK(disarm() == 1, "file fault fired");
        CHECK(st == NVIMGCODEC_STATUS_INTERNAL_ERROR && empty(&img),
              "unreadable file is INTERNAL_ERROR");
        CHECK(g_live == live, "unreadable file frees its buffer");
    }
}

/* ---- libtiff client callbacks (TIFFClientOpen contract) ------------------ */

static void test_tiff_callbacks(void)
{
#ifdef MAINSTREAM_HAVE_TIFF
    unsigned char src[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    unsigned char buf[16];
    TiffMemory rd = {src, sizeof src, sizeof src, 0, 0};
    TiffMemory wr = {NULL, 0, 0, 0, 1};
    long live = g_live;

    /* Reads: short at the end, empty past it, nothing for a negative count. */
    rd.pos = 6;
    CHECK(tiff_read(&rd, buf, 8) == 2 && buf[0] == 7 && buf[1] == 8, "read clamps at end");
    rd.pos = 100;
    CHECK(tiff_read(&rd, buf, 4) == 0, "read past end returns 0");
    CHECK(tiff_read(&rd, buf, -1) == 0, "negative read count");
    CHECK(tiff_write(&rd, buf, 4) == 0, "read-only handle refuses writes");
    CHECK(tiff_size(&rd) == sizeof src, "size proc");

    /* Seeks: SET/CUR/END; bad whence and overflow are errors. */
    CHECK(tiff_seek(&rd, 3, SEEK_SET) == 3, "seek set");
    CHECK(tiff_seek(&rd, 2, SEEK_CUR) == 5, "seek cur");
    CHECK(tiff_seek(&rd, 0, SEEK_END) == sizeof src, "seek end");
    CHECK(tiff_seek(&rd, 0, 42) == (toff_t)-1, "seek bad whence");
    CHECK(tiff_seek(&rd, (toff_t)SIZE_MAX, SEEK_END) == (toff_t)-1, "seek overflow");
    CHECK(tiff_close(&rd) == 0, "close proc");

    /* Writes: grow, zero-fill a gap left by a seek past the end. */
    CHECK(tiff_write(&wr, src, 4) == 4 && wr.size == 4, "write grows");
    CHECK(tiff_seek(&wr, 10, SEEK_SET) == 10, "seek past end of written data");
    CHECK(tiff_write(&wr, src, 2) == 2 && wr.size == 12, "write after gap");
    CHECK(wr.data && memcmp(wr.data, src, 4) == 0 && wr.data[4] == 0 && wr.data[9] == 0 &&
              wr.data[10] == 1,
          "gap is zero-filled");
    CHECK(tiff_write(&wr, src, -1) == 0, "negative write count");
    arm("realloc", 1);
    wr.pos = wr.capacity;
    CHECK(tiff_write(&wr, src, 1) == 0, "write fails when growth fails");
    CHECK(disarm() == 1, "realloc fault fired");
    /* Called through a volatile pointer: inlined with these constant positions,
     * GCC 16 -O3 reports the memcpy it cannot see is unreachable (-Warray-bounds). */
    tmsize_t (*volatile write_far)(thandle_t, void *, tmsize_t) = tiff_write;
    wr.pos = SIZE_MAX - 1;
    CHECK(write_far(&wr, src, 4) == 0, "write past SIZE_MAX");
    wr.pos = SIZE_MAX / 2 + 2;
    CHECK(write_far(&wr, src, 1) == 0, "capacity doubling overflow");
    free(wr.data);
    CHECK(g_live == live, "tiff callbacks balance");
#endif
}

static void test_tiff_faults(void)
{
#ifdef MAINSTREAM_HAVE_TIFF
    size_t len = 0;
    unsigned char *tiff = load("rgb_32x24.tiff", &len);
    CHECK(tiff != NULL, "TIFF fixture");
    if (!tiff)
        return;
    decode_fault("TIFF decode, output allocation fails", tiff, len, NVIMGCODEC_FORMAT_TIFF,
                 "malloc", 1, NVIMGCODEC_STATUS_EXECUTION_FAILED);
    decode_fault("TIFF decode, open fails", tiff, len, NVIMGCODEC_FORMAT_TIFF, "TIFFClientOpen", 1,
                 NVIMGCODEC_STATUS_BAD_CODESTREAM);
    encode_fault("TIFF encode, open fails", NVIMGCODEC_FORMAT_TIFF, "TIFFClientOpen", 1,
                 NVIMGCODEC_STATUS_EXECUTION_FAILED);
    encode_fault("TIFF encode, scanline write fails", NVIMGCODEC_FORMAT_TIFF, "TIFFWriteScanline",
                 1, NVIMGCODEC_STATUS_EXECUTION_FAILED);
    free(tiff);
#endif
}

/* ---- JPEG backends ------------------------------------------------------ */

static void test_jpeg_faults(void)
{
#ifdef MAINSTREAM_HAVE_TURBOJPEG
    size_t len = 0;
    unsigned char *jpeg = load("rgb_32x24.jpg", &len);
    unsigned char *corrupt;
    CHECK(jpeg != NULL, "JPEG fixture");
    if (!jpeg)
        return;
    corrupt = scan_corrupted(jpeg, len);
    CHECK(corrupt != NULL, "JPEG with corrupt scan data");
    if (!corrupt) {
        free(jpeg);
        return;
    }

    /* Forced turbojpeg: its failure is final. */
    setenv("NVIMGCODEC_DECODER_BACKEND", "turbojpeg", 1);
    setenv("NVIMGCODEC_ENCODER_BACKEND", "turbojpeg", 1);
    decode_fault("forced turbojpeg, init fails", jpeg, len, 0, "tjInitDecompress", 1,
                 NVIMGCODEC_STATUS_EXECUTION_FAILED);
    decode_fault("forced turbojpeg, output allocation fails", jpeg, len, 0, "malloc", 1,
                 NVIMGCODEC_STATUS_EXECUTION_FAILED);
    decode_fault("forced turbojpeg, decompress rejects the stream", jpeg, len, 0, "tjDecompress2",
                 1, NVIMGCODEC_STATUS_BAD_CODESTREAM);
    encode_fault("forced turbojpeg, init fails", 0, "tjInitCompress", 1,
                 NVIMGCODEC_STATUS_EXECUTION_FAILED);
    encode_fault("forced turbojpeg, compress fails", 0, "tjCompress", 1,
                 NVIMGCODEC_STATUS_EXECUTION_FAILED);
    encode_fault("forced turbojpeg, output copy fails", 0, "malloc", 1,
                 NVIMGCODEC_STATUS_EXECUTION_FAILED);
    decode_fault("forced turbojpeg, corrupt scan data", corrupt, len, 0, "none", 0,
                 NVIMGCODEC_STATUS_BAD_CODESTREAM);
    unsetenv("NVIMGCODEC_DECODER_BACKEND");
    unsetenv("NVIMGCODEC_ENCODER_BACKEND");

#ifdef MAINSTREAM_HAVE_GST_JPEG
    /* Automatic selection falls back to a GStreamer JPEG element. */
    decode_fault("auto, turbojpeg init fails, GStreamer decodes", jpeg, len, 0, "tjInitDecompress",
                 1, NVIMGCODEC_STATUS_SUCCESS);
    decode_fault("auto, turbojpeg allocation fails, GStreamer decodes", jpeg, len, 0, "malloc", 1,
                 NVIMGCODEC_STATUS_SUCCESS);
    encode_fault("auto, turbojpeg init fails, GStreamer encodes", 0, "tjInitCompress", 1,
                 NVIMGCODEC_STATUS_SUCCESS);
    encode_fault("auto, turbojpeg output copy fails, GStreamer encodes", 0, "malloc", 1,
                 NVIMGCODEC_STATUS_SUCCESS);

    /* The fallback encoder honors the quality setting. */
    {
        unsigned char rgb[32 * 24 * 3];
        unsigned char *lo = NULL, *hi = NULL;
        size_t lo_len = 0, hi_len = 0;
        size_t i;
        for (i = 0; i < sizeof rgb; i++)
            rgb[i] = (unsigned char)((i * 131) ^ (i >> 3));
        arm("tjInitCompress", 1);
        CHECK(nvimgcodec_encode_rgb(rgb, 32, 24, 0, 10, &lo, &lo_len) == NVIMGCODEC_STATUS_SUCCESS,
              "fallback encode q10");
        disarm();
        arm("tjInitCompress", 1);
        CHECK(nvimgcodec_encode_rgb(rgb, 32, 24, 0, 100, &hi, &hi_len) == NVIMGCODEC_STATUS_SUCCESS,
              "fallback encode q100");
        disarm();
        CHECK(lo && hi && lo_len < hi_len, "fallback encoder quality changes the size");
        nvimgcodec_free(lo);
        nvimgcodec_free(hi);
    }

    /* libjpeg-turbo rejects the stream and every GStreamer decoder fails too:
     * the stream is still the cause, so the status is BAD_CODESTREAM. */
    {
        NvImgCodecImage img;
        long live = g_live;
        memset(&img, 0xa5, sizeof img);
        g_fault_fn2 = "gst_app_sink_try_pull_sample";
        CHECK(nvimgcodec_decode_mem(corrupt, len, &img) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "auto, turbojpeg rejects, GStreamer fallback fails");
        g_fault_fn2 = NULL;
        CHECK(empty(&img) && g_live == live, "rejected everywhere leaves nothing");
    }
    /* nvImageCodec moves to its next decoder when one fails: in auto mode a
     * GStreamer JPEG decoder that fails hands the image to the next one. */
    {
        static const char *decoders[] = {"vajpegdec", "jpegdec", "avdec_mjpeg"};
        int available = 0;
        for (size_t i = 0; i < sizeof decoders / sizeof decoders[0]; i++) {
            GstElementFactory *f = gst_element_factory_find(decoders[i]);
            if (f) {
                available++;
                gst_object_unref(f);
            }
        }
        g_fault_fn2 = "tjInitDecompress";
        decode_fault("auto, first GStreamer decoder fails, the next decodes", jpeg, len, 0,
                     "gst_app_sink_try_pull_sample", 1,
                     available > 1 ? NVIMGCODEC_STATUS_SUCCESS
                                   : NVIMGCODEC_STATUS_EXECUTION_FAILED);
        g_fault_fn2 = NULL;
    }
    {
        NvImgCodecImage img;
        long live = g_live;
        memset(&img, 0xa5, sizeof img);
        arm("tjDecompress2", 1);
        g_fault_fn2 = "gst_app_sink_try_pull_sample";
        CHECK(nvimgcodec_decode_mem(jpeg, len, &img) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "auto, turbojpeg decompress rejects, GStreamer fallback fails");
        g_fault_fn2 = NULL;
        CHECK(disarm() == 1 && empty(&img) && g_live == live, "both rejections leave nothing");
    }
    CHECK(nvimgcodec_decode_mem_ex(corrupt, len, NVIMGCODEC_DECODE_FAST_DCT,
                                   &(NvImgCodecImage){0}) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "auto, flagged decode of a stream turbojpeg rejects");
    /* Header: nondefault decode flags require libjpeg-turbo. */
    {
        NvImgCodecImage img = {0};
        arm("tjInitDecompress", 1);
        CHECK(nvimgcodec_decode_mem_ex(jpeg, len, NVIMGCODEC_DECODE_FAST_DCT, &img) ==
                  NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED,
              "auto, flagged decode without libjpeg-turbo");
        CHECK(disarm() == 1 && empty(&img), "flagged decode leaves nothing");
    }

    /* Forced VA backend: GStreamer decode failure returns its status directly,
     * and non-default encode flags or chroma are reported unsupported. */
    {
        unsigned char rgb[32 * 24 * 3];
        unsigned char *out = NULL;
        size_t out_len = 0;
        NvImgCodecImage img = {0};
        memset(rgb, 0x40, sizeof rgb);
        setenv("NVIMGCODEC_DECODER_BACKEND", "va", 1);
        setenv("NVIMGCODEC_ENCODER_BACKEND", "va", 1);
        deny("vajpegdec", NULL, NULL);
        CHECK(nvimgcodec_decode_mem(corrupt, len, &img) == NVIMGCODEC_STATUS_MISSED_DEPENDENCIES,
              "forced va decode without vajpegdec returns MISSED_DEPENDENCIES");
        deny(NULL, NULL, NULL);
        CHECK(nvimgcodec_encode_rgb_ex(rgb, 32, 24, 0, 80, 1, 0, &out, &out_len) ==
                  NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED,
              "forced va encode rejects non-444 chroma");
        CHECK(out == NULL && out_len == 0, "rejected va encode leaves no output");
        unsetenv("NVIMGCODEC_DECODER_BACKEND");
        unsetenv("NVIMGCODEC_ENCODER_BACKEND");
    }

    /* No turbojpeg result and no GStreamer JPEG element either. */
    deny("vajpegdec", "jpegdec", "avdec_mjpeg");
    decode_fault("auto, turbojpeg rejects, no GStreamer decoder", corrupt, len, 0, "none", 0,
                 NVIMGCODEC_STATUS_BAD_CODESTREAM);
    decode_fault("auto, no decoder left", jpeg, len, 0, "tjInitDecompress", 1,
                 NVIMGCODEC_STATUS_EXECUTION_FAILED);
    deny("vajpegenc", "jpegenc", "avenc_mjpeg");
    encode_fault("auto, no encoder left", 0, "tjInitCompress", 1,
                 NVIMGCODEC_STATUS_EXECUTION_FAILED);
    deny(NULL, NULL, NULL);
#endif
    free(corrupt);
    free(jpeg);
#endif
}

/* ---- VA JPEG encoder pipeline choices (no VA device needed) ------------- */

/* GStreamer docs: vajpegenc's sink pad takes NV12 only, in system or VA
 * memory, while jpegenc takes RGB. jpegenc and vajpegenc both have a
 * "quality" property; avenc_mjpeg has none. */
static void test_va_encoder_choices(void)
{
#ifdef MAINSTREAM_HAVE_GST_JPEG
    CHECK(strcmp(gst_encoder_input_caps("vajpegenc"), "video/x-raw,format=NV12 ! ") == 0,
          "vajpegenc gets NV12 input caps");
    CHECK(strcmp(gst_encoder_input_caps("jpegenc"), "") == 0, "jpegenc takes RGB as is");
    CHECK(strcmp(gst_encoder_input_caps("avenc_mjpeg"), "") == 0, "avenc_mjpeg needs no caps");
    CHECK(strcmp(gst_encoder_input_caps("pngenc"), "") == 0, "pngenc needs no caps");
    CHECK(gst_encoder_has_quality("vajpegenc"), "vajpegenc takes quality");
    CHECK(gst_encoder_has_quality("jpegenc"), "jpegenc takes quality");
    CHECK(!gst_encoder_has_quality("avenc_mjpeg"), "avenc_mjpeg has no quality property");
    CHECK(!gst_encoder_has_quality("openjpegenc"), "openjpegenc gets no JPEG quality");
#endif
}

/* ---- GStreamer decode/encode pipelines ---------------------------------- */

static void test_gst_faults(void)
{
#ifdef MAINSTREAM_HAVE_GST_JPEG
    size_t plen = 0, jlen = 0;
    unsigned char *png = load("rgb_32x24.png", &plen);
    unsigned char *jp2 = load("rgb_32x24.jp2", &jlen);
    const int P = NVIMGCODEC_FORMAT_PNG;
    const int EXEC = NVIMGCODEC_STATUS_EXECUTION_FAILED;
    const int MISSED = NVIMGCODEC_STATUS_MISSED_DEPENDENCIES;
    CHECK(png && jp2, "PNG/JP2 fixtures");
    if (!png || !jp2)
        goto done;

    /* Missing plugins. */
    deny("pngdec", "pngenc", NULL);
    CHECK(nvimgcodec_decode_mem_format(png, plen, P, &(NvImgCodecImage){0}) == MISSED,
          "PNG decode without pngdec");
    encode_fault("PNG encode without pngenc", P, "none", 0, MISSED);
    deny("openjpegdec", "openjpegenc", NULL);
    CHECK(nvimgcodec_decode_mem_format(jp2, jlen, NVIMGCODEC_FORMAT_JPEG2K,
                                       &(NvImgCodecImage){0}) == MISSED,
          "JP2 decode without openjpegdec");
    encode_fault("JP2 encode without openjpegenc", NVIMGCODEC_FORMAT_JPEG2K, "none", 0, MISSED);
    deny("videoconvert", NULL, NULL);
    CHECK(nvimgcodec_decode_mem_format(png, plen, P, &(NvImgCodecImage){0}) == MISSED,
          "decode without videoconvert");
    encode_fault("encode without videoconvert", P, "none", 0, MISSED);
    deny("appsink", NULL, NULL);
    CHECK(nvimgcodec_decode_mem_format(png, plen, P, &(NvImgCodecImage){0}) == MISSED,
          "decode without appsink");
    deny(NULL, NULL, NULL);

    /* Decode pipeline failures. */
    decode_fault("decode, launch fails", png, plen, P, "gst_parse_launch", 1, EXEC);
    decode_fault("decode, appsrc missing", png, plen, P, "gst_bin_get_by_name", 1, EXEC);
    decode_fault("decode, PLAYING fails", png, plen, P, "gst_element_set_state", 1, EXEC);
    decode_fault("decode, input buffer fails", png, plen, P, "gst_buffer_new_allocate", 1, EXEC);
    decode_fault("decode, push refused", png, plen, P, "gst_app_src_push_buffer", 1, EXEC);
    decode_fault("decode, EOS refused", png, plen, P, "gst_app_src_end_of_stream", 1, EXEC);
    decode_fault("decode, no sample", png, plen, P, "gst_app_sink_try_pull_sample", 1, EXEC);
    decode_fault("decode, sample without caps", png, plen, P, "gst_sample_get_caps", 1, EXEC);
    decode_fault("decode, map fails", png, plen, P, "gst_buffer_map", 1, EXEC);
    decode_fault("decode, output allocation fails", png, plen, P, "malloc", 1, EXEC);
    memset(&g_meta, 0, sizeof g_meta);
    g_meta.stride[0] = 1;
    decode_fault("decode, video meta stride shorter than a row", png, plen, P, "video_meta", 1,
                 EXEC);

    /* Decoder output with GstVideoMeta: rows follow the meta stride. */
    {
        NvImgCodecImage img = {0};
        g_meta.stride[0] = 32 * 3;
        arm("video_meta", 1);
        CHECK(nvimgcodec_decode_mem_format(png, plen, P, &img) == NVIMGCODEC_STATUS_SUCCESS,
              "decode with video meta");
        CHECK(disarm() == 1, "video meta consulted");
        CHECK(img.width == 32 && img.height == 24 && img.data && img.data[0] == 0 &&
                  img.data[1] == 1 && img.data[2] == 75,
              "video meta decode keeps pixels");
        nvimgcodec_image_reset(&img);
    }

    /* Encode pipeline failures. */
    encode_fault("encode, launch fails", P, "gst_parse_launch", 1, EXEC);
    encode_fault("encode, appsrc missing", P, "gst_bin_get_by_name", 1, EXEC);
    encode_fault("encode, PLAYING fails", P, "gst_element_set_state", 1, EXEC);
    encode_fault("encode, video info fails", P, "gst_video_info_set_format", 1, EXEC);
    encode_fault("encode, input buffer fails", P, "gst_buffer_new_allocate", 1, EXEC);
    encode_fault("encode, input map fails", P, "gst_buffer_map", 1, EXEC);
    encode_fault("encode, push refused", P, "gst_app_src_push_buffer", 1, EXEC);
    encode_fault("encode, EOS refused", P, "gst_app_src_end_of_stream", 1, EXEC);
    encode_fault("encode, no sample", P, "gst_app_sink_try_pull_sample", 1, EXEC);
    encode_fault("encode, output map fails", P, "gst_buffer_map", 2, EXEC);
    encode_fault("encode, output shorter than any image", P, "gst_buffer_map_short", 2, EXEC);
    encode_fault("encode, output allocation fails", P, "malloc", 1, EXEC);

done:
    free(png);
    free(jp2);
#endif
}

int main(void)
{
    unsetenv("NVIMGCODEC_BACKEND");
    unsetenv("NVIMGCODEC_DECODER_BACKEND");
    unsetenv("NVIMGCODEC_ENCODER_BACKEND");
    test_file_faults();
    test_tiff_callbacks();
    test_tiff_faults();
    test_jpeg_faults();
    test_gst_faults();
    test_va_encoder_choices();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvimgcodec faults: all checks passed\n");
    return 0;
}
