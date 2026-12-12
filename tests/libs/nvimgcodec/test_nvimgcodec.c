/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for portable nvImageCodec from public docs, not the impl:
 *   https://docs.nvidia.com/cuda/nvimagecodec/
 *   Decoder().read(path) / decode(bytes) → Image with width/height
 *   JPEG in/out via turbojpeg and/or VA vajpegdec (not CUDA nvJPEG extras)
 *
 * Fixture rgb_32x24.jpg is a baseline JPEG whose SOF is 32x24 (ITU-T T.81).
 * rgb_32x24.png, rgb_32x24.tiff and rgb_32x24.jp2 hold the same 32x24 RGB
 * picture. The PNG and TIFF are lossless: their samples were read from the
 * files with the PNG (RFC 2083) and TIFF 6.0 layouts, not from this library.
 * rgb_32x24_multi.tiff page 0 is that picture; page 1 is solid red with
 * 16-bit samples. Status codes are the public nvImageCodec C API values.
 * Live decode/encode SKIP only if no portable JPEG decoder is available.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nvimgcodec.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#ifndef NVIMGCODEC_FIXTURE_JPEG
#define NVIMGCODEC_FIXTURE_JPEG "rgb_32x24.jpg"
#endif
#ifndef NVIMGCODEC_FIXTURE_DIR
#define NVIMGCODEC_FIXTURE_DIR "."
#endif

static unsigned char *slurp(const char *path, size_t *len)
{
    FILE *fp;
    unsigned char *buf;
    long sz;

    fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    sz = ftell(fp);
    if (sz <= 0) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);
    buf = malloc((size_t)sz);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    if (fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *len = (size_t)sz;
    return buf;
}

static void test_jpeg_sof_info(const unsigned char *jpeg, size_t len)
{
    uint32_t w = 0, h = 0;
    CHECK(nvimgcodec_jpeg_info(NULL, 0, &w, &h) != NVIMGCODEC_STATUS_SUCCESS, "info null");
    CHECK(nvimgcodec_jpeg_info(jpeg, 3, &w, &h) != NVIMGCODEC_STATUS_SUCCESS, "info truncated");
    CHECK(nvimgcodec_jpeg_info(jpeg, len, &w, &h) == NVIMGCODEC_STATUS_SUCCESS, "info sof");
    CHECK(w == 32 && h == 24, "fixture SOF is 32x24");
}

static void test_bad_inputs(void)
{
    NvImgCodecImage img;
    unsigned char *enc = NULL;
    size_t elen = 0;
    unsigned char rgb[8];

    memset(&img, 0, sizeof img);
    CHECK(nvimgcodec_decode_mem(NULL, 4, &img) == NVIMGCODEC_STATUS_INVALID_PARAMETER, "dec null");
    CHECK(nvimgcodec_decode_file(NULL, &img) == NVIMGCODEC_STATUS_INVALID_PARAMETER, "file null");
    CHECK(nvimgcodec_decode_mem("notjpeg", 7, &img) != NVIMGCODEC_STATUS_SUCCESS, "dec garbage");
    CHECK(nvimgcodec_encode_rgb(NULL, 2, 2, 0, 90, &enc, &elen) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "enc null rgb");
    CHECK(nvimgcodec_encode_rgb(rgb, 0, 2, 0, 90, &enc, &elen) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "enc zero width");
}

static void test_decode_fixture(const unsigned char *jpeg, size_t len)
{
    NvImgCodecImage img;
    NvImgCodecImage from_file;

    memset(&img, 0, sizeof img);
    CHECK(nvimgcodec_decode_mem(jpeg, len, &img) == NVIMGCODEC_STATUS_SUCCESS, "decode mem");
    CHECK(img.width == 32, "decoded width 32");
    CHECK(img.height == 24, "decoded height 24");
    CHECK(img.channels == 3, "decoded RGB channels");
    CHECK(img.data != NULL, "decoded host pointer");
    CHECK(img.nbytes >= 32u * 24u * 3u, "decoded nbytes");
    CHECK(img.stride >= 32u * 3u, "decoded stride");
    nvimgcodec_image_reset(&img);
    CHECK(img.data == NULL, "reset frees");

    memset(&from_file, 0, sizeof from_file);
    CHECK(nvimgcodec_decode_file(NVIMGCODEC_FIXTURE_JPEG, &from_file) == NVIMGCODEC_STATUS_SUCCESS,
          "decode file");
    CHECK(from_file.width == 32 && from_file.height == 24, "file 32x24");
    nvimgcodec_image_reset(&from_file);
}

static void test_encode_roundtrip(void)
{
    const uint32_t w = 16, h = 8;
    unsigned char rgb[16 * 8 * 3];
    unsigned char *jpeg = NULL;
    size_t jlen = 0;
    NvImgCodecImage img;
    uint32_t i;

    for (i = 0; i < w * h; i++) {
        rgb[i * 3 + 0] = (unsigned char)(i & 0xff);
        rgb[i * 3 + 1] = 40;
        rgb[i * 3 + 2] = 200;
    }
    if (nvimgcodec_encode_rgb(rgb, w, h, 0, 85, &jpeg, &jlen) != NVIMGCODEC_STATUS_SUCCESS) {
        printf("note: encode roundtrip unavailable (no turbojpeg/vajpegenc/jpegenc)\n");
        return;
    }
    CHECK(jpeg != NULL && jlen > 4 && jpeg[0] == 0xff && jpeg[1] == 0xd8, "jpeg soi");
    memset(&img, 0, sizeof img);
    CHECK(nvimgcodec_decode_mem(jpeg, jlen, &img) == NVIMGCODEC_STATUS_SUCCESS, "roundtrip decode");
    CHECK(img.width == w && img.height == h && img.channels == 3, "roundtrip size");
    nvimgcodec_image_reset(&img);
    nvimgcodec_free(jpeg);
}

static void test_progressive_optimized_jpeg(void)
{
    unsigned char rgb[16 * 8 * 3] = {0};
    unsigned char *jpeg = NULL;
    size_t len = 0;
    int has_progressive_sof = 0;
    NvImgCodecImage image = {0};

    if (!nvimgcodec_has_turbojpeg())
        return;
    CHECK(
        nvimgcodec_encode_rgb_ex(rgb, 16, 8, 0, 75, 2,
                                 NVIMGCODEC_ENCODE_PROGRESSIVE | NVIMGCODEC_ENCODE_OPTIMIZE_HUFFMAN,
                                 &jpeg, &len) == NVIMGCODEC_STATUS_SUCCESS,
        "progressive optimized JPEG encode");
    if (!jpeg)
        return;
    for (size_t i = 0; i + 1 < len; i++) {
        if (jpeg[i] == 0xff && jpeg[i + 1] == 0xda)
            break;
        if (jpeg[i] == 0xff && jpeg[i + 1] == 0xc2)
            has_progressive_sof = 1;
    }
    CHECK(has_progressive_sof, "progressive JPEG SOF2 marker");
    CHECK(nvimgcodec_decode_mem(jpeg, len, &image) == NVIMGCODEC_STATUS_SUCCESS,
          "progressive JPEG decodes");
    CHECK(image.width == 16 && image.height == 8, "progressive JPEG dimensions");
    nvimgcodec_image_reset(&image);
    nvimgcodec_free(jpeg);
}

/* ---- JPEG marker parsing (ITU-T T.81 annex B) ---------------------------- */

/* SOFn segment for a 3-component 8-bit frame of width x height. */
static size_t put_sof(unsigned char *p, unsigned char marker, unsigned width, unsigned height)
{
    static const unsigned char comps[9] = {1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1};
    p[0] = 0xff;
    p[1] = marker;
    p[2] = 0;
    p[3] = 17; /* Lf = 8 + 3 * Nf */
    p[4] = 8;  /* P */
    p[5] = (unsigned char)(height >> 8);
    p[6] = (unsigned char)height;
    p[7] = (unsigned char)(width >> 8);
    p[8] = (unsigned char)width;
    p[9] = 3;
    memcpy(p + 10, comps, sizeof comps);
    return 19;
}

static int info_of(const unsigned char *p, size_t len, uint32_t *w, uint32_t *h)
{
    *w = 0;
    *h = 0;
    return nvimgcodec_jpeg_info(p, len, w, h);
}

static void test_jpeg_info_markers(void)
{
    /* Every start-of-frame marker in T.81 table B.1 carries the frame size. */
    static const unsigned char sofs[] = {0xc0, 0xc1, 0xc2, 0xc3, 0xc5, 0xc6, 0xc7,
                                         0xc9, 0xca, 0xcb, 0xcd, 0xce, 0xcf};
    unsigned char buf[96];
    uint32_t w, h;
    size_t n, k;

    for (k = 0; k < sizeof sofs; k++) {
        buf[0] = 0xff;
        buf[1] = 0xd8;
        n = 2 + put_sof(buf + 2, sofs[k], 640, 480);
        CHECK(info_of(buf, n, &w, &h) == NVIMGCODEC_STATUS_SUCCESS && w == 640 && h == 480,
              "every T.81 SOFn marker reports the frame size");
    }

    /* DHT (C4), JPG (C8) and DAC (CC) share the Cx range but are not frames:
     * their bodies must be skipped, and the later SOF0 gives the size. */
    {
        static const unsigned char not_frames[] = {0xc4, 0xc8, 0xcc};
        for (k = 0; k < sizeof not_frames; k++) {
            n = 0;
            buf[n++] = 0xff;
            buf[n++] = 0xd8;
            buf[n++] = 0xff;
            buf[n++] = not_frames[k];
            buf[n++] = 0;
            buf[n++] = 9;
            memset(buf + n, 0x11, 7);
            n += 7;
            n += put_sof(buf + n, 0xc0, 32, 24);
            CHECK(info_of(buf, n, &w, &h) == NVIMGCODEC_STATUS_SUCCESS && w == 32 && h == 24,
                  "DHT/JPG/DAC segments are skipped, not read as a frame header");
        }
    }

    /* B.1.1.2: any marker may be preceded by fill bytes 0xFF; RSTm and TEM
     * stand alone without a length; APPn segments are skipped by length. */
    n = 0;
    buf[n++] = 0xff;
    buf[n++] = 0xd8;
    buf[n++] = 0xff;
    buf[n++] = 0xff;
    buf[n++] = 0xff;
    buf[n++] = 0xd3; /* RST3 */
    buf[n++] = 0xff;
    buf[n++] = 0x01; /* TEM */
    buf[n++] = 0xff;
    buf[n++] = 0xe0; /* APP0, length 6 */
    buf[n++] = 0;
    buf[n++] = 6;
    memcpy(buf + n, "JFIF", 4);
    n += 4;
    n += put_sof(buf + n, 0xc0, 32, 24);
    CHECK(info_of(buf, n, &w, &h) == NVIMGCODEC_STATUS_SUCCESS && w == 32 && h == 24,
          "fill bytes, RST, TEM and APP0 precede SOF0");

    /* A stray non-marker byte between segments is skipped as libjpeg does. */
    n = 0;
    buf[n++] = 0xff;
    buf[n++] = 0xd8;
    buf[n++] = 0x00;
    n += put_sof(buf + n, 0xc0, 7, 5);
    CHECK(info_of(buf, n, &w, &h) == NVIMGCODEC_STATUS_SUCCESS && w == 7 && h == 5,
          "extraneous byte before SOF0");

    /* Error cases: each must be BAD_CODESTREAM, not a size. */
    {
        static const unsigned char no_soi[] = {0x00, 0xd8, 0xff, 0xc0, 0, 0};
        static const unsigned char only_fill[] = {0xff, 0xd8, 0xff, 0xff, 0xff};
        static const unsigned char no_length[] = {0xff, 0xd8, 0xff, 0xe0};
        static const unsigned char short_len[] = {0xff, 0xd8, 0xff, 0xe0, 0x00, 0x01, 0, 0};
        static const unsigned char overrun[] = {0xff, 0xd8, 0xff, 0xe0, 0x00, 0x40, 0, 0};
        static const unsigned char short_sof[] = {0xff, 0xd8, 0xff, 0xc0, 0x00, 0x05, 8, 0, 24};
        static const unsigned char sos_first[] = {0xff, 0xd8, 0xff, 0xda, 0x00, 0x02, 0xff, 0xd9};
        static const unsigned char eoi_only[] = {0xff, 0xd8, 0xff, 0xd9, 0x00, 0x00};
        CHECK(info_of(no_soi, sizeof no_soi, &w, &h) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "missing SOI");
        CHECK(info_of(only_fill, sizeof only_fill, &w, &h) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "stream ends in fill bytes");
        CHECK(info_of(no_length, sizeof no_length, &w, &h) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "marker without its length field");
        CHECK(info_of(short_len, sizeof short_len, &w, &h) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "segment length below 2");
        CHECK(info_of(overrun, sizeof overrun, &w, &h) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "segment length runs past the end");
        CHECK(info_of(short_sof, sizeof short_sof, &w, &h) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "SOF segment too short for Y and X");
        CHECK(info_of(sos_first, sizeof sos_first, &w, &h) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "scan before any frame header");
        CHECK(info_of(eoi_only, sizeof eoi_only, &w, &h) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "no frame header at all");
    }
    /* X = 0 is forbidden by T.81 B.2.2. */
    buf[0] = 0xff;
    buf[1] = 0xd8;
    n = 2 + put_sof(buf + 2, 0xc0, 0, 24);
    CHECK(info_of(buf, n, &w, &h) == NVIMGCODEC_STATUS_BAD_CODESTREAM, "zero frame width");
    CHECK(nvimgcodec_jpeg_info(buf, n, NULL, &h) == NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "NULL width out");
    CHECK(nvimgcodec_jpeg_info(buf, n, &w, NULL) == NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "NULL height out");
}

/* ---- helpers for pixel checks ------------------------------------------ */

static unsigned char *fixture(const char *name, size_t *len)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", NVIMGCODEC_FIXTURE_DIR, name);
    return slurp(path, len);
}

static const unsigned char *px(const NvImgCodecImage *img, uint32_t x, uint32_t y)
{
    return img->data + (size_t)y * img->stride + (size_t)x * 3u;
}

static int px_is(const NvImgCodecImage *img, uint32_t x, uint32_t y, int r, int g, int b)
{
    const unsigned char *p = px(img, x, y);
    return p[0] == r && p[1] == g && p[2] == b;
}

/* Mean absolute sample difference between two decoded RGB images. */
static double mean_abs_diff(const NvImgCodecImage *a, const NvImgCodecImage *b)
{
    double sum = 0;
    uint32_t x, y, c;
    if (a->width != b->width || a->height != b->height)
        return 1e9;
    for (y = 0; y < a->height; y++)
        for (x = 0; x < a->width; x++)
            for (c = 0; c < 3; c++)
                sum += abs((int)px(a, x, y)[c] - (int)px(b, x, y)[c]);
    return sum / ((double)a->width * a->height * 3.0);
}

static int image_is_packed_rgb(const NvImgCodecImage *img, uint32_t w, uint32_t h)
{
    return img->width == w && img->height == h && img->channels == 3 && img->data &&
           img->stride >= w * 3u && img->nbytes >= (size_t)img->stride * (h - 1) + w * 3u;
}

static int image_is_empty(const NvImgCodecImage *img)
{
    return img->data == NULL && img->width == 0 && img->height == 0 && img->nbytes == 0;
}

/* Deterministic RGB pattern with padded rows (pad bytes are 0xEE). */
static unsigned char *pattern(uint32_t w, uint32_t h, uint32_t stride)
{
    unsigned char *rgb = malloc((size_t)stride * h);
    uint32_t x, y;
    if (!rgb)
        return NULL;
    memset(rgb, 0xee, (size_t)stride * h);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            unsigned char *p = rgb + (size_t)y * stride + (size_t)x * 3u;
            p[0] = (unsigned char)(x * 37 + y * 11);
            p[1] = (unsigned char)(y * 53 + 7);
            p[2] = (unsigned char)((x ^ y) * 29);
        }
    return rgb;
}

static int same_as_pattern(const NvImgCodecImage *img, const unsigned char *rgb, uint32_t w,
                           uint32_t h, uint32_t stride)
{
    uint32_t y;
    if (!image_is_packed_rgb(img, w, h))
        return 0;
    for (y = 0; y < h; y++)
        if (memcmp(px(img, 0, y), rgb + (size_t)y * stride, (size_t)w * 3u) != 0)
            return 0;
    return 1;
}

/* ---- JPEG decode options and errors ------------------------------------ */

static void test_jpeg_decode_options(const unsigned char *jpeg, size_t len)
{
    NvImgCodecImage img;
    unsigned char *corrupt;
    int flags;

    memset(&img, 0, sizeof img);
    CHECK(nvimgcodec_decode_mem(jpeg, len, NULL) == NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "NULL output image");
    CHECK(nvimgcodec_decode_mem_ex(jpeg, len, 4, &img) == NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "undefined decode flag");
    CHECK(nvimgcodec_decode_mem(jpeg, 3, &img) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "3-byte stream");
    CHECK(nvimgcodec_decode_mem("\x89PNG\r\n\x1a\n", 8, &img) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "PNG bytes are not a JPEG code stream");

    for (flags = 1; flags <= 3; flags++) {
        int st = nvimgcodec_decode_mem_ex(jpeg, len, flags, &img);
        if (nvimgcodec_has_turbojpeg()) {
            CHECK(st == NVIMGCODEC_STATUS_SUCCESS && image_is_packed_rgb(&img, 32, 24),
                  "fast DCT/upsample decode with libjpeg-turbo");
        }
        else {
            CHECK(st == NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED, "fast flags need libjpeg-turbo");
        }
        nvimgcodec_image_reset(&img);
    }

    /* A valid SOI followed by garbage is not decodable, and leaves no image. */
    corrupt = malloc(len);
    if (!corrupt)
        return;
    memcpy(corrupt, jpeg, len);
    memset(corrupt + 2, 0x5a, len - 2);
    CHECK(nvimgcodec_decode_mem(corrupt, len, &img) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "corrupt JPEG is BAD_CODESTREAM");
    CHECK(image_is_empty(&img), "failed decode leaves an empty image");
    CHECK(nvimgcodec_decode_mem_ex(corrupt, len, NVIMGCODEC_DECODE_FAST_DCT, &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "corrupt JPEG with flags is BAD_CODESTREAM");
    CHECK(image_is_empty(&img), "failed flagged decode leaves an empty image");

    /* SOF0 whose length field is shorter than the frame header. */
    {
        static const unsigned char bad_sof[] = {0xff, 0xd8, 0xff, 0xc0, 0x00, 0x04, 0x08,
                                                0x00, 0xff, 0xd9, 0x00, 0x00, 0x00, 0x00};
        CHECK(nvimgcodec_decode_mem(bad_sof, sizeof bad_sof, &img) ==
                  NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "JPEG with a malformed frame header is BAD_CODESTREAM");
        CHECK(image_is_empty(&img), "malformed frame header leaves an empty image");
    }

    /* Entropy-coded data cut short: either a clean failure, or a decoder that
     * conceals the missing rows still reports the full frame size. */
    {
        int st = nvimgcodec_decode_mem(jpeg, len * 2 / 3, &img);
        if (st == NVIMGCODEC_STATUS_SUCCESS)
            CHECK(image_is_packed_rgb(&img, 32, 24), "concealed truncated JPEG is 32x24");
        else
            CHECK(st == NVIMGCODEC_STATUS_BAD_CODESTREAM && image_is_empty(&img),
                  "truncated JPEG is BAD_CODESTREAM and leaves an empty image");
        nvimgcodec_image_reset(&img);
    }

    /* decode_mem_format with FORMAT_JPEG is the JPEG decoder. */
    CHECK(nvimgcodec_decode_mem_format(jpeg, len, NVIMGCODEC_FORMAT_JPEG, &img) ==
                  NVIMGCODEC_STATUS_SUCCESS &&
              image_is_packed_rgb(&img, 32, 24),
          "FORMAT_JPEG decodes the JPEG fixture");
    nvimgcodec_image_reset(&img);
    free(corrupt);
}

static void test_decode_file_errors(void)
{
    NvImgCodecImage img;
    char path[1024];
    FILE *fp;

    memset(&img, 0, sizeof img);
    CHECK(nvimgcodec_decode_file(NVIMGCODEC_FIXTURE_JPEG, NULL) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "file NULL out");
    /* nvImageCodec has no file status: a file it cannot open or read comes
     * back from the C API as INTERNAL_ERROR. */
    CHECK(nvimgcodec_decode_file(NVIMGCODEC_FIXTURE_DIR "/does-not-exist.jpg", &img) ==
              NVIMGCODEC_STATUS_INTERNAL_ERROR,
          "missing file is INTERNAL_ERROR");
    CHECK(image_is_empty(&img), "missing file leaves an empty image");
    CHECK(nvimgcodec_decode_file(NVIMGCODEC_FIXTURE_DIR, &img) == NVIMGCODEC_STATUS_INTERNAL_ERROR,
          "a directory cannot be read as a file");
    snprintf(path, sizeof path, "%s/nvimgcodec-empty-%ld.jpg",
             getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (long)getpid());
    fp = fopen(path, "wb");
    if (fp) {
        fclose(fp);
        /* A readable empty file holds no code stream. */
        CHECK(nvimgcodec_decode_file(path, &img) == NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "empty file is BAD_CODESTREAM");
        remove(path);
    }
    /* Permission bits do not stop root, so only check them as another user. */
    snprintf(path, sizeof path, "%s/nvimgcodec-noread-%ld.jpg",
             getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (long)getpid());
    fp = fopen(path, "wb");
    if (fp && geteuid() != 0) {
        fputs("\xff\xd8", fp);
        fclose(fp);
        fp = NULL;
        if (chmod(path, 0) == 0)
            CHECK(nvimgcodec_decode_file(path, &img) == NVIMGCODEC_STATUS_INTERNAL_ERROR,
                  "unreadable file is INTERNAL_ERROR");
    }
    if (fp)
        fclose(fp);
    remove(path);
    CHECK(nvimgcodec_decode_file(NVIMGCODEC_FIXTURE_DIR "/rgb_32x24.png", &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "decode_file reads JPEG code streams only");
    nvimgcodec_image_reset(NULL);
}

/* The JPEG fixture shows the same picture as the lossless PNG fixture. */
static void test_jpeg_matches_png(const unsigned char *jpeg, size_t len)
{
    NvImgCodecImage j, p;
    unsigned char *png;
    size_t plen = 0;

    memset(&j, 0, sizeof j);
    memset(&p, 0, sizeof p);
    png = fixture("rgb_32x24.png", &plen);
    if (!png)
        return;
    if (nvimgcodec_decode_mem(jpeg, len, &j) == NVIMGCODEC_STATUS_SUCCESS &&
        nvimgcodec_decode_mem_format(png, plen, NVIMGCODEC_FORMAT_PNG, &p) ==
            NVIMGCODEC_STATUS_SUCCESS)
        CHECK(mean_abs_diff(&j, &p) < 6.0, "JPEG fixture pixels match the PNG picture");
    nvimgcodec_image_reset(&j);
    nvimgcodec_image_reset(&p);
    free(png);
}

/* ---- backend selection (header: NVIMGCODEC_{DECODER,ENCODER}_BACKEND) ---- */

static void clear_backend_env(void)
{
    unsetenv("NVIMGCODEC_BACKEND");
    unsetenv("NVIMGCODEC_DECODER_BACKEND");
    unsetenv("NVIMGCODEC_ENCODER_BACKEND");
}

static void test_backend_selection(const unsigned char *jpeg, size_t len)
{
    NvImgCodecImage img;
    unsigned char rgb[8 * 8 * 3];
    unsigned char *out = NULL;
    size_t out_len = 0;
    const int tj = nvimgcodec_has_turbojpeg();
    const int vadec = nvimgcodec_has_vajpegdec();
    const int vaenc = nvimgcodec_has_vajpegenc();
    const char *b, *auto_dec;
    int st;

    memset(&img, 0, sizeof img);
    memset(rgb, 128, sizeof rgb);

    clear_backend_env();
    b = auto_dec = nvimgcodec_backend();
    CHECK(strcmp(b, "turbojpeg") == 0 || strcmp(b, "vajpegdec") == 0 || strcmp(b, "jpegdec") == 0 ||
              strcmp(b, "avdec_mjpeg") == 0 || strcmp(b, "none") == 0,
          "auto decoder is a portable JPEG decoder");
    CHECK((strcmp(b, "none") == 0) == !nvimgcodec_available(), "auto decoder none iff unavailable");
    b = nvimgcodec_encoder_backend();
    CHECK(strcmp(b, "turbojpeg") == 0 || strcmp(b, "vajpegenc") == 0 || strcmp(b, "jpegenc") == 0 ||
              strcmp(b, "avenc_mjpeg") == 0 || strcmp(b, "none") == 0,
          "auto encoder is a portable JPEG encoder");
    setenv("NVIMGCODEC_DECODER_BACKEND", "auto", 1);
    setenv("NVIMGCODEC_ENCODER_BACKEND", "auto", 1);
    CHECK(strcmp(nvimgcodec_backend(), auto_dec) == 0,
          "auto decoder setting keeps the normal preference");
    CHECK(strcmp(nvimgcodec_encoder_backend(), b) == 0, "auto encoder keeps the normal preference");

    /* Forced libjpeg-turbo, both directions. */
    clear_backend_env();
    setenv("NVIMGCODEC_DECODER_BACKEND", "turbojpeg", 1);
    setenv("NVIMGCODEC_ENCODER_BACKEND", "turbojpeg", 1);
    CHECK(strcmp(nvimgcodec_backend(), tj ? "turbojpeg" : "none") == 0, "forced turbojpeg decoder");
    CHECK(strcmp(nvimgcodec_encoder_backend(), tj ? "turbojpeg" : "none") == 0,
          "forced turbojpeg encoder");
    CHECK(nvimgcodec_available() == tj, "forced turbojpeg availability");
    st = nvimgcodec_decode_mem(jpeg, len, &img);
    CHECK(tj ? st == NVIMGCODEC_STATUS_SUCCESS : st == NVIMGCODEC_STATUS_MISSED_DEPENDENCIES,
          "forced turbojpeg decode");
    nvimgcodec_image_reset(&img);
    st = nvimgcodec_encode_rgb(rgb, 8, 8, 0, 90, &out, &out_len);
    CHECK(tj ? st == NVIMGCODEC_STATUS_SUCCESS : st == NVIMGCODEC_STATUS_MISSED_DEPENDENCIES,
          "forced turbojpeg encode");
    nvimgcodec_free(out);
    out = NULL;
    /* A stream turbojpeg rejects is not retried on another decoder. */
    {
        unsigned char bad[64];
        memset(bad, 0x5a, sizeof bad);
        bad[0] = 0xff;
        bad[1] = 0xd8;
        CHECK(nvimgcodec_decode_mem(bad, sizeof bad, &img) ==
                  (tj ? NVIMGCODEC_STATUS_BAD_CODESTREAM : NVIMGCODEC_STATUS_MISSED_DEPENDENCIES),
              "forced turbojpeg corrupt stream is BAD_CODESTREAM");
    }

    /* Forced VA, through the legacy variable for both directions. */
    clear_backend_env();
    setenv("NVIMGCODEC_BACKEND", "va", 1);
    CHECK(strcmp(nvimgcodec_backend(), vadec ? "vajpegdec" : "none") == 0, "forced VA decoder");
    CHECK(strcmp(nvimgcodec_encoder_backend(), vaenc ? "vajpegenc" : "none") == 0,
          "forced VA encoder");
    CHECK(nvimgcodec_available() == vadec, "forced VA availability");
    /* VA JPEG decoders have a minimum picture size (VCN: 64x64), above the
     * 32x24 fixture, so forced VA decodes its own 64x64 red fixture. */
    size_t va_len = 0;
    unsigned char *va_jpeg = fixture("va_red_64x64.jpg", &va_len);
    CHECK(va_jpeg != NULL, "VA fixture");
    st = va_jpeg ? nvimgcodec_decode_mem(va_jpeg, va_len, &img) : NVIMGCODEC_STATUS_INTERNAL_ERROR;
    free(va_jpeg);
    if (vadec)
        CHECK(st == NVIMGCODEC_STATUS_SUCCESS && image_is_packed_rgb(&img, 64, 64) &&
                  px(&img, 32, 32)[0] > 200 && px(&img, 32, 32)[1] < 60 && px(&img, 32, 32)[2] < 60,
              "VA decode");
    else
        CHECK(st == NVIMGCODEC_STATUS_MISSED_DEPENDENCIES, "VA decode without vajpegdec");
    nvimgcodec_image_reset(&img);
    /* The code stream is parsed before any decoder runs, so a corrupt
     * stream is BAD_CODESTREAM whether or not vajpegdec exists. */
    {
        unsigned char bad[64];
        memset(bad, 0x5a, sizeof bad);
        bad[0] = 0xff;
        bad[1] = 0xd8;
        CHECK(nvimgcodec_decode_mem(bad, sizeof bad, &img) == NVIMGCODEC_STATUS_BAD_CODESTREAM &&
                  image_is_empty(&img),
              "forced VA corrupt stream is BAD_CODESTREAM");
    }
    st = nvimgcodec_encode_rgb(rgb, 8, 8, 0, 90, &out, &out_len);
    if (vaenc)
        CHECK(st == NVIMGCODEC_STATUS_SUCCESS && out && out[0] == 0xff && out[1] == 0xd8,
              "VA encode");
    else
        CHECK(st == NVIMGCODEC_STATUS_MISSED_DEPENDENCIES && out == NULL && out_len == 0,
              "VA encode without vajpegenc");
    nvimgcodec_free(out);
    out = NULL;

    /* A direction setting overrides the legacy default for that direction. */
    setenv("NVIMGCODEC_DECODER_BACKEND", "turbojpeg", 1);
    CHECK(strcmp(nvimgcodec_backend(), tj ? "turbojpeg" : "none") == 0,
          "decoder setting overrides legacy");
    CHECK(strcmp(nvimgcodec_encoder_backend(), vaenc ? "vajpegenc" : "none") == 0,
          "encoder keeps legacy VA");
    clear_backend_env();
}

/* ---- JPEG encode parameters --------------------------------------------- */

/* Sampling factors (Hi << 4 | Vi) of the first frame component. */
static int luma_sampling(const unsigned char *j, size_t len)
{
    size_t i;
    for (i = 2; i + 12 < len; i++)
        if (j[i] == 0xff && (j[i + 1] == 0xc0 || j[i + 1] == 0xc1 || j[i + 1] == 0xc2))
            return j[i + 11];
    return -1;
}

static void test_jpeg_encode_params(void)
{
    const uint32_t w = 16, h = 16, stride = 16 * 3 + 5;
    unsigned char *rgb = pattern(w, h, stride);
    unsigned char *out = NULL;
    size_t out_len = 0;
    NvImgCodecImage img;
    static const int expect_sampling[3] = {0x22, 0x21, 0x11}; /* 4:2:0, 4:2:2, 4:4:4 */
    int chroma, st;

    memset(&img, 0, sizeof img);
    if (!rgb)
        return;
    CHECK(nvimgcodec_encode_rgb_ex(rgb, w, h, stride, 90, 3, 0, &out, &out_len) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "chroma 3 undefined");
    CHECK(nvimgcodec_encode_rgb_ex(rgb, w, h, stride, 90, -1, 0, &out, &out_len) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "negative chroma");
    CHECK(nvimgcodec_encode_rgb_ex(rgb, w, h, stride, 90, 0, 4, &out, &out_len) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "undefined encode flag");
    CHECK(nvimgcodec_encode_rgb(rgb, w, h, w * 3 - 1, 90, &out, &out_len) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "stride shorter than a row");
    CHECK(nvimgcodec_encode_rgb(rgb, w, 0, 0, 90, &out, &out_len) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "zero height");
    CHECK(nvimgcodec_encode_rgb(rgb, w, h, 0, 90, NULL, &out_len) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "NULL output pointer");
    CHECK(nvimgcodec_encode_rgb(rgb, w, h, 0, 90, &out, NULL) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "NULL output length");
    CHECK(nvimgcodec_encode_rgb(rgb, 0x7fffffffu, h, 0, 90, &out, &out_len) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "width whose RGB row overflows int");

    for (chroma = 0; chroma <= 2; chroma++) {
        st = nvimgcodec_encode_rgb_ex(rgb, w, h, stride, 95, chroma, 0, &out, &out_len);
        if (!nvimgcodec_has_turbojpeg() && chroma != 0) {
            CHECK(st == NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED, "chroma needs turbojpeg");
            continue;
        }
        CHECK(st == NVIMGCODEC_STATUS_SUCCESS, "chroma subsampling encode");
        if (st != NVIMGCODEC_STATUS_SUCCESS)
            continue;
        if (nvimgcodec_has_turbojpeg())
            CHECK(luma_sampling(out, out_len) == expect_sampling[chroma],
                  "SOF luma sampling factors match the chroma request");
        CHECK(nvimgcodec_decode_mem(out, out_len, &img) == NVIMGCODEC_STATUS_SUCCESS &&
                  image_is_packed_rgb(&img, w, h),
              "chroma subsampled JPEG decodes");
        nvimgcodec_image_reset(&img);
        nvimgcodec_free(out);
        out = NULL;
    }

    /* Quality 0 selects the default; values above 100 act as 100. */
    {
        int q0, q100;
        size_t len0 = 0, len100 = 0, len200 = 0;
        q0 = nvimgcodec_encode_rgb(rgb, w, h, stride, 0, &out, &len0);
        nvimgcodec_free(out);
        out = NULL;
        q100 = nvimgcodec_encode_rgb(rgb, w, h, stride, 100, &out, &len100);
        nvimgcodec_free(out);
        out = NULL;
        CHECK(q0 == NVIMGCODEC_STATUS_SUCCESS && q100 == NVIMGCODEC_STATUS_SUCCESS,
              "quality 0 and 100 encode");
        CHECK(nvimgcodec_encode_rgb(rgb, w, h, stride, 250, &out, &len200) ==
                  NVIMGCODEC_STATUS_SUCCESS,
              "quality above 100 encodes");
        CHECK(len200 == len100, "quality above 100 equals quality 100");
        CHECK(len0 < len100, "default quality is below 100");
        nvimgcodec_free(out);
        out = NULL;
    }

    /* Padded stride: decoded content follows the pattern, not the pad bytes. */
    if (nvimgcodec_encode_rgb_ex(rgb, w, h, stride, 100, 2, 0, &out, &out_len) ==
        NVIMGCODEC_STATUS_SUCCESS) {
        NvImgCodecImage ref;
        memset(&ref, 0, sizeof ref);
        ref.width = w;
        ref.height = h;
        ref.stride = stride;
        ref.data = rgb;
        CHECK(nvimgcodec_decode_mem(out, out_len, &img) == NVIMGCODEC_STATUS_SUCCESS &&
                  mean_abs_diff(&img, &ref) < 8.0,
              "padded-stride JPEG roundtrip keeps content");
        nvimgcodec_image_reset(&img);
        nvimgcodec_free(out);
        out = NULL;
    }

    /* Huffman optimization alone: honored or reported unsupported. */
    st = nvimgcodec_encode_rgb_ex(rgb, w, h, stride, 90, 0, NVIMGCODEC_ENCODE_OPTIMIZE_HUFFMAN,
                                  &out, &out_len);
    CHECK(st == NVIMGCODEC_STATUS_SUCCESS || st == NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED,
          "optimize-only encode");
    if (st == NVIMGCODEC_STATUS_SUCCESS)
        CHECK(out && out[0] == 0xff && out[1] == 0xd8, "optimized JPEG SOI");
    else
        CHECK(out == NULL && out_len == 0, "unsupported encode leaves no output");
    nvimgcodec_free(out);
    free(rgb);
}

/* ---- non-JPEG formats ---------------------------------------------------- */

static void test_format_decode_errors(void)
{
    NvImgCodecImage img;
    unsigned char buf[64];

    memset(&img, 0, sizeof img);
    memset(buf, 0, sizeof buf);
    CHECK(nvimgcodec_decode_mem_format(NULL, 8, NVIMGCODEC_FORMAT_PNG, &img) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "format NULL bytes");
    CHECK(nvimgcodec_decode_mem_format(buf, 8, NVIMGCODEC_FORMAT_PNG, NULL) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "format NULL out");
    CHECK(nvimgcodec_decode_mem_format(buf, sizeof buf, 99, &img) ==
              NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED,
          "unknown format");
    CHECK(nvimgcodec_decode_mem_format_ex(buf, sizeof buf, NVIMGCODEC_FORMAT_PNG, 1, &img) ==
              NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED,
          "image index > 0 only for multi-image TIFF");
    CHECK(nvimgcodec_decode_mem_format_ex(buf, sizeof buf, NVIMGCODEC_FORMAT_JPEG, 1, &img) ==
              NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED,
          "JPEG has a single image");

    /* Signatures: TIFF 6.0 header, JP2 signature box, PNG signature. */
    CHECK(nvimgcodec_decode_mem_format(buf, 3, NVIMGCODEC_FORMAT_TIFF, &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "TIFF shorter than a header");
    CHECK(nvimgcodec_decode_mem_format(buf, sizeof buf, NVIMGCODEC_FORMAT_TIFF, &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "TIFF without byte-order mark");
    CHECK(nvimgcodec_decode_mem_format(buf, 11, NVIMGCODEC_FORMAT_JPEG2K, &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "JP2 shorter than the signature box");
    CHECK(nvimgcodec_decode_mem_format(buf, sizeof buf, NVIMGCODEC_FORMAT_JPEG2K, &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "JP2 without signature box");
    CHECK(nvimgcodec_decode_mem_format(buf, 23, NVIMGCODEC_FORMAT_PNG, &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "PNG shorter than signature + IHDR");
    CHECK(nvimgcodec_decode_mem_format(buf, sizeof buf, NVIMGCODEC_FORMAT_PNG, &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "PNG without signature");

    /* Valid TIFF headers (both byte orders) whose first IFD is out of range. */
    memcpy(buf, "II*\0\xf0\xff\0\0", 8);
    CHECK(nvimgcodec_decode_mem_format(buf, sizeof buf, NVIMGCODEC_FORMAT_TIFF, &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "little-endian TIFF with bad IFD offset");
    CHECK(image_is_empty(&img), "bad TIFF leaves an empty image");
    memcpy(buf, "MM\0*\0\0\xff\xf0", 8);
    CHECK(nvimgcodec_decode_mem_format(buf, sizeof buf, NVIMGCODEC_FORMAT_TIFF, &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "big-endian TIFF with bad IFD offset");
    memset(buf, 0, sizeof buf);
}

static void test_png_tiff_fixtures(void)
{
    NvImgCodecImage png, tif, page1, img;
    unsigned char *pbytes, *tbytes, *mbytes;
    size_t plen = 0, tlen = 0, mlen = 0;

    memset(&png, 0, sizeof png);
    memset(&tif, 0, sizeof tif);
    memset(&page1, 0, sizeof page1);
    memset(&img, 0, sizeof img);
    pbytes = fixture("rgb_32x24.png", &plen);
    tbytes = fixture("rgb_32x24.tiff", &tlen);
    mbytes = fixture("rgb_32x24_multi.tiff", &mlen);
    CHECK(pbytes && tbytes && mbytes, "PNG/TIFF fixtures");
    if (!pbytes || !tbytes || !mbytes)
        goto done;

    CHECK(nvimgcodec_decode_mem_format(pbytes, plen, NVIMGCODEC_FORMAT_PNG, &png) ==
              NVIMGCODEC_STATUS_SUCCESS,
          "PNG fixture decodes");
    CHECK(image_is_packed_rgb(&png, 32, 24), "PNG fixture is 32x24 RGB");
    if (png.data) {
        CHECK(px_is(&png, 0, 0, 0, 1, 75), "PNG (0,0)");
        CHECK(px_is(&png, 15, 12, 120, 121, 79), "PNG (15,12)");
        CHECK(px_is(&png, 31, 0, 242, 2, 75), "PNG (31,0)");
        CHECK(px_is(&png, 31, 23, 250, 229, 86), "PNG (31,23)");
    }

    CHECK(nvimgcodec_decode_mem_format(tbytes, tlen, NVIMGCODEC_FORMAT_TIFF, &tif) ==
              NVIMGCODEC_STATUS_SUCCESS,
          "TIFF fixture decodes");
    CHECK(image_is_packed_rgb(&tif, 32, 24), "TIFF fixture is 32x24 RGB");
    if (tif.data && png.data)
        CHECK(mean_abs_diff(&tif, &png) == 0.0, "lossless TIFF equals lossless PNG");

    /* Multi-image TIFF: page 0 is the picture, page 1 solid 16-bit red. */
    CHECK(nvimgcodec_decode_mem_format_ex(mbytes, mlen, NVIMGCODEC_FORMAT_TIFF, 0, &img) ==
                  NVIMGCODEC_STATUS_SUCCESS &&
              mean_abs_diff(&img, &png) == 0.0,
          "multi-page TIFF page 0");
    nvimgcodec_image_reset(&img);
    CHECK(nvimgcodec_decode_mem_format_ex(mbytes, mlen, NVIMGCODEC_FORMAT_TIFF, 1, &page1) ==
              NVIMGCODEC_STATUS_SUCCESS,
          "multi-page TIFF page 1");
    if (image_is_packed_rgb(&page1, 32, 24))
        CHECK(px_is(&page1, 0, 0, 255, 0, 0) && px_is(&page1, 31, 23, 255, 0, 0) &&
                  px_is(&page1, 17, 9, 255, 0, 0),
              "page 1 is solid red");
    else
        CHECK(0, "page 1 is 32x24 RGB");
    CHECK(nvimgcodec_decode_mem_format_ex(mbytes, mlen, NVIMGCODEC_FORMAT_TIFF, 2, &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "image index past the last page");
    CHECK(image_is_empty(&img), "missing page leaves an empty image");
    CHECK(nvimgcodec_decode_mem_format_ex(mbytes, mlen, NVIMGCODEC_FORMAT_TIFF, 70000u, &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "image index beyond any TIFF directory number");

    /* Truncated TIFF: header and IFD intact, strip data cut off. */
    CHECK(nvimgcodec_decode_mem_format(tbytes, 200, NVIMGCODEC_FORMAT_TIFF, &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "TIFF cut before its IFD");
    CHECK(image_is_empty(&img), "truncated TIFF leaves an empty image");

    /* PNG IHDR with zero width is invalid (PNG spec 11.2.2). */
    {
        unsigned char *bad = malloc(plen);
        if (bad) {
            memcpy(bad, pbytes, plen);
            memset(bad + 16, 0, 4);
            CHECK(nvimgcodec_decode_mem_format(bad, plen, NVIMGCODEC_FORMAT_PNG, &img) ==
                      NVIMGCODEC_STATUS_BAD_CODESTREAM,
                  "PNG zero width");
            /* Valid signature and IHDR, corrupt image data. */
            memcpy(bad, pbytes, plen);
            memset(bad + 33, 0x5a, plen - 33);
            CHECK(nvimgcodec_decode_mem_format(bad, plen, NVIMGCODEC_FORMAT_PNG, &img) !=
                      NVIMGCODEC_STATUS_SUCCESS,
                  "corrupt PNG data fails");
            CHECK(image_is_empty(&img), "corrupt PNG leaves an empty image");
            free(bad);
        }
    }

done:
    nvimgcodec_image_reset(&png);
    nvimgcodec_image_reset(&tif);
    nvimgcodec_image_reset(&page1);
    free(pbytes);
    free(tbytes);
    free(mbytes);
}

static void test_jp2_fixture(void)
{
    NvImgCodecImage jp2, png, img;
    unsigned char *jbytes, *pbytes;
    size_t jlen = 0, plen = 0;

    memset(&jp2, 0, sizeof jp2);
    memset(&png, 0, sizeof png);
    memset(&img, 0, sizeof img);
    jbytes = fixture("rgb_32x24.jp2", &jlen);
    pbytes = fixture("rgb_32x24.png", &plen);
    CHECK(jbytes && pbytes, "JP2 fixture");
    if (!jbytes || !pbytes)
        goto done;
    CHECK(nvimgcodec_decode_mem_format(jbytes, jlen, NVIMGCODEC_FORMAT_JPEG2K, &jp2) ==
              NVIMGCODEC_STATUS_SUCCESS,
          "JP2 fixture decodes");
    CHECK(image_is_packed_rgb(&jp2, 32, 24), "JP2 fixture is 32x24 RGB");
    if (nvimgcodec_decode_mem_format(pbytes, plen, NVIMGCODEC_FORMAT_PNG, &png) ==
        NVIMGCODEC_STATUS_SUCCESS)
        CHECK(mean_abs_diff(&jp2, &png) < 4.0, "JP2 fixture shows the PNG picture");

    /* JP2 signature box but no image header box (ISO 15444-1 I.5.3.1). */
    {
        unsigned char noihdr[40];
        memset(noihdr, 0, sizeof noihdr);
        memcpy(noihdr, jbytes, 12);
        CHECK(nvimgcodec_decode_mem_format(noihdr, sizeof noihdr, NVIMGCODEC_FORMAT_JPEG2K, &img) ==
                  NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "JP2 without ihdr");
        /* Truncated after the header boxes: codestream missing. */
        CHECK(nvimgcodec_decode_mem_format(jbytes, 80, NVIMGCODEC_FORMAT_JPEG2K, &img) !=
                  NVIMGCODEC_STATUS_SUCCESS,
              "truncated JP2 fails");
        CHECK(image_is_empty(&img), "truncated JP2 leaves an empty image");
    }
done:
    nvimgcodec_image_reset(&jp2);
    nvimgcodec_image_reset(&png);
    free(jbytes);
    free(pbytes);
}

/* Rewrite one first-IFD entry of a TIFF to LONG `value` (TIFF 6.0 sec. 2). */
static int tiff_set_tag(unsigned char *t, size_t len, unsigned tag, uint32_t value)
{
    const int le = t[0] == 'I';
    uint32_t ifd, n, i;
#define RD16(p) (le ? (uint32_t)(p)[0] | (uint32_t)(p)[1] << 8 : (uint32_t)(p)[0] << 8 | (p)[1])
#define RD32(p) (le ? RD16(p) | RD16((p) + 2) << 16 : RD16(p) << 16 | RD16((p) + 2))
    ifd = RD32(t + 4);
    if ((size_t)ifd + 2 > len)
        return 0;
    n = RD16(t + ifd);
    for (i = 0; i < n && (size_t)ifd + 2 + 12 * (i + 1) <= len; i++) {
        unsigned char *e = t + ifd + 2 + 12 * i;
        if (RD16(e) != tag)
            continue;
        e[2] = le ? 4 : 0;
        e[3] = le ? 0 : 4;
        e[4] = le ? 1 : 0;
        e[5] = 0;
        e[6] = 0;
        e[7] = le ? 0 : 1;
        e[le ? 8 : 11] = (unsigned char)value;
        e[le ? 9 : 10] = (unsigned char)(value >> 8);
        e[le ? 10 : 9] = (unsigned char)(value >> 16);
        e[le ? 11 : 8] = (unsigned char)(value >> 24);
        return 1;
    }
    return 0;
#undef RD16
#undef RD32
}

/* Well-formed TIFF structure whose image cannot be produced. */
static void test_tiff_unreadable_images(void)
{
    const uint32_t w = 5, h = 3;
    unsigned char *rgb = pattern(w, h, w * 3);
    unsigned char *t = NULL;
    size_t tlen = 0;
    NvImgCodecImage img;

    memset(&img, 0, sizeof img);
    if (!rgb)
        return;
    if (nvimgcodec_encode_rgb_format(rgb, w, h, 0, NVIMGCODEC_FORMAT_TIFF, &t, &tlen) !=
        NVIMGCODEC_STATUS_SUCCESS) {
        free(rgb);
        return;
    }
    /* Compression 2 (CCITT 1D) is defined for bilevel images only. */
    CHECK(tiff_set_tag(t, tlen, 259, 2), "patch Compression");
    CHECK(nvimgcodec_decode_mem_format(t, tlen, NVIMGCODEC_FORMAT_TIFF, &img) ==
              NVIMGCODEC_STATUS_BAD_CODESTREAM,
          "RGB TIFF with bilevel-only compression");
    CHECK(image_is_empty(&img), "undecodable TIFF leaves an empty image");
    nvimgcodec_free(t);
    t = NULL;

    /* An RGB row of 0x60000000 pixels does not fit 32-bit sizes. */
    if (nvimgcodec_encode_rgb_format(rgb, w, h, 0, NVIMGCODEC_FORMAT_TIFF, &t, &tlen) ==
        NVIMGCODEC_STATUS_SUCCESS) {
        CHECK(tiff_set_tag(t, tlen, 256, 0x60000000u), "patch ImageWidth");
        CHECK(nvimgcodec_decode_mem_format(t, tlen, NVIMGCODEC_FORMAT_TIFF, &img) ==
                  NVIMGCODEC_STATUS_BAD_CODESTREAM,
              "TIFF too wide for an RGB buffer");
        CHECK(image_is_empty(&img), "oversized TIFF leaves an empty image");
    }
    nvimgcodec_free(t);
    free(rgb);
}

static void test_format_encode(void)
{
    /* Odd width: rows are not a multiple of 4 bytes; stride is padded. */
    const uint32_t w = 5, h = 3, stride = 5 * 3 + 2;
    unsigned char *rgb = pattern(w, h, stride);
    unsigned char *out = NULL;
    size_t out_len = 0;
    NvImgCodecImage img;
    int st;

    memset(&img, 0, sizeof img);
    if (!rgb)
        return;
    CHECK(nvimgcodec_encode_rgb_format(NULL, w, h, 0, NVIMGCODEC_FORMAT_PNG, &out, &out_len) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "format encode NULL rgb");
    CHECK(nvimgcodec_encode_rgb_format(rgb, w, h, 0, NVIMGCODEC_FORMAT_PNG, NULL, &out_len) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "format encode NULL out");
    CHECK(nvimgcodec_encode_rgb_format(rgb, w, h, 0, NVIMGCODEC_FORMAT_PNG, &out, NULL) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "format encode NULL length");
    CHECK(nvimgcodec_encode_rgb_format(rgb, 0, h, 0, NVIMGCODEC_FORMAT_PNG, &out, &out_len) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "format encode zero width");
    CHECK(nvimgcodec_encode_rgb_format(rgb, w, 0, 0, NVIMGCODEC_FORMAT_PNG, &out, &out_len) ==
              NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "format encode zero height");
    CHECK(nvimgcodec_encode_rgb_format(rgb, 0x7fffffffu, h, 0, NVIMGCODEC_FORMAT_PNG, &out,
                                       &out_len) == NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "format encode row overflows int");
    CHECK(nvimgcodec_encode_rgb_format(rgb, w, h, w * 3 - 1, NVIMGCODEC_FORMAT_PNG, &out,
                                       &out_len) == NVIMGCODEC_STATUS_INVALID_PARAMETER,
          "format encode short stride");
    CHECK(nvimgcodec_encode_rgb_format(rgb, w, h, 0, 99, &out, &out_len) ==
                  NVIMGCODEC_STATUS_CODESTREAM_UNSUPPORTED &&
              out == NULL && out_len == 0,
          "format encode unknown format");

    /* Lossless formats roundtrip exactly, honoring the padded stride. */
    st = nvimgcodec_encode_rgb_format(rgb, w, h, stride, NVIMGCODEC_FORMAT_PNG, &out, &out_len);
    CHECK(st == NVIMGCODEC_STATUS_SUCCESS, "PNG encode");
    if (st == NVIMGCODEC_STATUS_SUCCESS) {
        CHECK(out_len > 8 && memcmp(out, "\x89PNG\r\n\x1a\n", 8) == 0, "PNG signature");
        CHECK(nvimgcodec_decode_mem_format(out, out_len, NVIMGCODEC_FORMAT_PNG, &img) ==
                      NVIMGCODEC_STATUS_SUCCESS &&
                  same_as_pattern(&img, rgb, w, h, stride),
              "PNG roundtrip is exact");
        nvimgcodec_image_reset(&img);
    }
    nvimgcodec_free(out);
    out = NULL;

    st = nvimgcodec_encode_rgb_format(rgb, w, h, stride, NVIMGCODEC_FORMAT_TIFF, &out, &out_len);
    CHECK(st == NVIMGCODEC_STATUS_SUCCESS, "TIFF encode");
    if (st == NVIMGCODEC_STATUS_SUCCESS) {
        CHECK(out_len > 8 && (memcmp(out, "II*\0", 4) == 0 || memcmp(out, "MM\0*", 4) == 0),
              "TIFF header");
        CHECK(nvimgcodec_decode_mem_format(out, out_len, NVIMGCODEC_FORMAT_TIFF, &img) ==
                      NVIMGCODEC_STATUS_SUCCESS &&
                  same_as_pattern(&img, rgb, w, h, stride),
              "TIFF roundtrip is exact");
        nvimgcodec_image_reset(&img);
    }
    nvimgcodec_free(out);
    out = NULL;

    st = nvimgcodec_encode_rgb_format(rgb, w, h, stride, NVIMGCODEC_FORMAT_JPEG2K, &out, &out_len);
    CHECK(st == NVIMGCODEC_STATUS_SUCCESS, "JP2 encode");
    if (st == NVIMGCODEC_STATUS_SUCCESS) {
        CHECK(out_len > 12 && memcmp(out + 4, "jP  ", 4) == 0, "JP2 signature box");
        CHECK(nvimgcodec_decode_mem_format(out, out_len, NVIMGCODEC_FORMAT_JPEG2K, &img) ==
                      NVIMGCODEC_STATUS_SUCCESS &&
                  image_is_packed_rgb(&img, w, h),
              "JP2 roundtrip size");
        if (img.data) {
            NvImgCodecImage ref;
            memset(&ref, 0, sizeof ref);
            ref.width = w;
            ref.height = h;
            ref.stride = stride;
            ref.data = rgb;
            CHECK(mean_abs_diff(&img, &ref) < 4.0, "JP2 roundtrip keeps content");
        }
        nvimgcodec_image_reset(&img);
    }
    nvimgcodec_free(out);
    out = NULL;

    st = nvimgcodec_encode_rgb_format(rgb, w, h, stride, NVIMGCODEC_FORMAT_JPEG, &out, &out_len);
    if (nvimgcodec_available())
        CHECK(st == NVIMGCODEC_STATUS_SUCCESS && out_len > 2 && out[0] == 0xff && out[1] == 0xd8,
              "JPEG format encode");
    nvimgcodec_free(out);
    out = NULL;
    free(rgb);

    /* A larger noisy image: the TIFF encoder output grows past 4 KiB. */
    {
        const uint32_t bw = 96, bh = 64;
        unsigned char *big = malloc((size_t)bw * bh * 3);
        uint32_t i, seed = 12345;
        if (!big)
            return;
        for (i = 0; i < bw * bh * 3; i++) {
            seed = seed * 1103515245u + 12345u;
            big[i] = (unsigned char)(seed >> 16);
        }
        CHECK(nvimgcodec_encode_rgb_format(big, bw, bh, 0, NVIMGCODEC_FORMAT_TIFF, &out,
                                           &out_len) == NVIMGCODEC_STATUS_SUCCESS &&
                  out_len > 4096,
              "large TIFF encode");
        if (out) {
            CHECK(nvimgcodec_decode_mem_format(out, out_len, NVIMGCODEC_FORMAT_TIFF, &img) ==
                          NVIMGCODEC_STATUS_SUCCESS &&
                      same_as_pattern(&img, big, bw, bh, bw * 3),
                  "large TIFF roundtrip is exact");
            nvimgcodec_image_reset(&img);
        }
        nvimgcodec_free(out);
        free(big);
    }
}

int main(void)
{
    size_t len = 0;
    unsigned char *jpeg;
    const char *backend;

    jpeg = slurp(NVIMGCODEC_FIXTURE_JPEG, &len);
    CHECK(jpeg != NULL && len > 4, "fixture rgb_32x24.jpg");
    if (!jpeg)
        return 1;

    CHECK(jpeg[0] == 0xff && jpeg[1] == 0xd8, "fixture SOI");
    backend = nvimgcodec_backend();
    CHECK(backend != NULL, "backend name");
    CHECK(strstr(backend, "nvjpeg") == NULL, "must not load CUDA nvJPEG extras");
    test_jpeg_sof_info(jpeg, len);
    test_jpeg_info_markers();
    test_bad_inputs();
    test_decode_file_errors();
    test_format_decode_errors();
    test_png_tiff_fixtures();
    test_jp2_fixture();
    test_format_encode();
    test_tiff_unreadable_images();

    if (!nvimgcodec_available()) {
        printf("SKIP no portable JPEG decoder\n");
        free(jpeg);
        return g_fail ? 1 : 0;
    }

    test_decode_fixture(jpeg, len);
    test_encode_roundtrip();
    test_progressive_optimized_jpeg();
    test_jpeg_decode_options(jpeg, len);
    test_jpeg_matches_png(jpeg, len);
    test_jpeg_encode_params();
    test_backend_selection(jpeg, len);
    free(jpeg);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvimgcodec: all checks passed (backend=%s)\n", nvimgcodec_backend());
    return 0;
}
